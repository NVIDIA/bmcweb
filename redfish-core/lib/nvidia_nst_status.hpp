/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES.
 * All rights reserved. SPDX-License-Identifier: Apache-2.0
 *
 * NST participant status (built into every bmcweb since 21 Nov 2026: the
 * Status block is the one documented NVIDIA addition beyond the NST
 * specification, read-only and composed from the Participant objects).
 *
 * Every NST participant on this Manager, the gateway daemon on a BMC and
 * each producer daemon on an HMC, publishes one object implementing
 * com.nvidia.Telemetry.Nst.Participant on its own service: five read-only
 * properties, Name, Role (Gateway, Producer), State (Stopped, Running,
 * Failed), Reason (None, Disabled, SettingsNotRead, LibraryNotReady,
 * InvalidConfiguration, TransportNotAllowed, IngressUnavailable,
 * LibraryLost) and Connected. The interface carries no method and no free
 * text; the participants watch the settings object and act on it on their
 * own. This file is generic: it discovers the participants only through
 * the object mapper by that interface name, any service, any path, treats
 * every one of them identically whatever its Role, and needs no change
 * when a new participant service appears. No service name, no object
 * path, no per-role rule lives here; the Participant interface is the
 * only contract between bmcweb and the daemons for lifecycle and state,
 * the settings object the only one for configuration.
 *
 * GET of the NST resource composes a standard Redfish Status block
 * {State, Health, Conditions[]} from all participants (composeStatus; the
 * table is in its comment). The PDI supplies the vocabulary only; the
 * mapping from participant states to Redfish State, Health and Condition
 * text is bmcweb's table, and every Condition text is one fixed sentence
 * per Reason with the participant's Name as its only argument.
 */
#pragma once

#include "async_resp.hpp"
#include "dbus_utility.hpp"
#include "logging.hpp"

#include <boost/system/error_code.hpp>
#include <nlohmann/json.hpp>

#include <array>
#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace redfish
{
namespace nvidia_nst_status
{

constexpr const char* participantIface = "com.nvidia.Telemetry.Nst.Participant";
constexpr std::array<std::string_view, 1> participantInterfaces = {
    participantIface};

/** One participant object as the mapper returned it and as GetAll filled
 *  it. Role, State and Reason are the PDI enum members without their
 *  prefix ("Gateway", "Running", "Disabled"). */
struct Participant
{
    std::string service;
    std::string path;
    std::string name;
    std::string role;
    std::string state;
    std::string reason;
    bool connected = false;
    bool answered = false; // GetAll replied
};

/** The last dotted member of a PDI enum value ("...State.Running" ->
 *  "Running"); the text unchanged when it has no dot. */
inline std::string enumMember(std::string_view value)
{
    const size_t dot = value.rfind('.');
    return std::string(
        dot == std::string_view::npos ? value : value.substr(dot + 1));
}

/** One Participant per (service, path) pair of the subtree, in mapper
 *  order: every service that implements the interface, whatever its name
 *  and wherever it put the object. */
inline std::vector<Participant> participantObjectsOf(
    const dbus::utility::MapperGetSubTreeResponse& subtree)
{
    std::vector<Participant> out;
    for (const auto& [path, services] : subtree)
    {
        for (const auto& [service, interfaces] : services)
        {
            Participant p;
            p.service = service;
            p.path = path;
            out.push_back(std::move(p));
        }
    }
    return out;
}

/** Fill a Participant from the GetAll of its Participant interface. Only
 *  Name, Role, State, Reason and Connected are read; any other property
 *  the object carries is ignored, and a missing one leaves the default. */
inline void unpackParticipant(
    const dbus::utility::DBusPropertiesMap& properties, Participant& p)
{
    for (const auto& [name, value] : properties)
    {
        if (name == "Name")
        {
            if (const auto* v = std::get_if<std::string>(&value))
            {
                p.name = *v;
            }
        }
        else if (name == "Role")
        {
            if (const auto* v = std::get_if<std::string>(&value))
            {
                p.role = enumMember(*v);
            }
        }
        else if (name == "State")
        {
            if (const auto* v = std::get_if<std::string>(&value))
            {
                p.state = enumMember(*v);
            }
        }
        else if (name == "Reason")
        {
            if (const auto* v = std::get_if<std::string>(&value))
            {
                p.reason = enumMember(*v);
            }
        }
        else if (name == "Connected")
        {
            if (const auto* v = std::get_if<bool>(&value))
            {
                p.connected = *v;
            }
        }
    }
    p.answered = true;
}

/** How a participant is named in a Condition: its Name (the daemon's
 *  stable short name, for lists); without one, its Role and service. */
inline std::string participantName(const Participant& p)
{
    if (!p.name.empty())
    {
        return p.name;
    }
    return (p.role.empty() ? std::string("participant") : p.role) + " (" +
           p.service + ")";
}

/** The Reason as it is written in a Condition: the short enumeration
 *  name, "None" when the participant gave none. */
inline std::string reasonWord(const Participant& p)
{
    return p.reason.empty() ? std::string("None") : p.reason;
}

/** The Condition text of a Failed participant (or one in a State this
 *  build does not know): "<Name>: Failed, <Reason>". */
inline std::string failedCondition(const Participant& p)
{
    return participantName(p) + ": Failed, " + reasonWord(p);
}

/** The Condition text of a Stopped participant while another one runs:
 *  "<Name>: Stopped, <Reason>". */
inline std::string stoppedCondition(const Participant& p)
{
    return participantName(p) + ": Stopped, " + reasonWord(p);
}

/** The Condition text of a Running participant whose link is not up:
 *  "<Name>: Running, not connected". */
inline std::string unconnectedCondition(const Participant& p)
{
    return participantName(p) + ": Running, not connected";
}

/** The Condition text of a participant the mapper listed whose property
 *  read failed (the signature of a hung daemon): "<label>: not answering",
 *  the label its Name when one was read, else the last segment of its
 *  object path with the service in parentheses, for example
 *  "participant (xyz.openbmc_project.NSM): not answering". */
inline std::string unansweredCondition(const Participant& p)
{
    if (!p.name.empty())
    {
        return p.name + ": not answering";
    }
    const size_t slash = p.path.rfind('/');
    const std::string segment =
        slash == std::string::npos ? p.path : p.path.substr(slash + 1);
    return segment + " (" + p.service + "): not answering";
}

inline nlohmann::json condition(const std::string& severity,
                                const std::string& text)
{
    return {{"MessageId", "ResourceEvent.1.3.ResourceStatusChanged" + severity},
            {"Severity", severity},
            {"Message", text}};
}

/**
 * The Redfish Status block for a set of participants. Pure. The table, in
 * precedence order (State, Health, Conditions):
 *
 *   1. no participant                -> UnavailableOffline, Warning, none
 *   2. any Failed                    -> Enabled, Critical,
 *                                       one per Failed ("<Name>: Failed,
 *                                       <Reason>")
 *   3. any listed participant that
 *      did not answer                -> Enabled, Warning, one per such
 *                                       participant ("<label>: not
 *                                       answering"), plus row 4's
 *                                       Conditions for the ones that did
 *   4. any Running not Connected, or
 *      Running and Stopped mixed     -> Enabled, Warning, one per Running
 *                                       not Connected ("<Name>: Running,
 *                                       not connected") and one per
 *                                       Stopped ("<Name>: Stopped,
 *                                       <Reason>")
 *   5. all Running and Connected     -> Enabled, OK, none
 *   6. all Stopped, every Reason
 *      Disabled                      -> Disabled, OK, none
 *   7. all Stopped, any Reason
 *      SettingsNotRead or
 *      LibraryNotReady               -> Starting, OK, none
 *
 * An empty set means the daemons are down (every participant publishes its
 * object from daemon start). A participant the mapper listed whose GetAll
 * failed is the signature of a hung daemon and is never left out: it is
 * row 3. Rows 6 and 7 apply only when every listed participant answered.
 * A State this build does not know counts as Failed. All
 * Stopped with a Reason the PDI does not give to a Stopped participant
 * (not Disabled, SettingsNotRead or LibraryNotReady) is Disabled, Warning,
 * with one Condition per such participant ("<Name>: Stopped, <Reason>").
 */
inline nlohmann::json composeStatus(
    const std::vector<Participant>& participants)
{
    size_t running = 0;
    size_t unconnected = 0; // Running participants whose link is not up
    size_t stopped = 0;
    size_t failed = 0;
    size_t unanswered = 0; // listed by the mapper, GetAll failed
    size_t disabled = 0;   // Stopped, Reason Disabled
    size_t startingUp = 0; // Stopped, Reason SettingsNotRead/LibraryNotReady
    for (const Participant& p : participants)
    {
        if (!p.answered)
        {
            ++unanswered;
        }
        else if (p.state == "Running")
        {
            ++running;
            if (!p.connected)
            {
                ++unconnected;
            }
        }
        else if (p.state == "Stopped")
        {
            ++stopped;
            if (p.reason == "Disabled")
            {
                ++disabled;
            }
            else if (p.reason == "SettingsNotRead" ||
                     p.reason == "LibraryNotReady")
            {
                ++startingUp;
            }
        }
        else
        {
            ++failed; // Failed, or a state this build does not know
        }
    }
    const size_t total = participants.size();

    std::string state;
    std::string health;
    nlohmann::json conditions = nlohmann::json::array();
    if (total == 0)
    {
        state = "UnavailableOffline";
        health = "Warning";
    }
    else if (failed > 0)
    {
        state = "Enabled";
        health = "Critical";
        for (const Participant& p : participants)
        {
            if (p.answered && p.state != "Running" && p.state != "Stopped")
            {
                conditions.push_back(condition("Critical", failedCondition(p)));
            }
        }
    }
    else if (unanswered > 0 ||
             (running > 0 && (unconnected > 0 || stopped > 0)))
    {
        state = "Enabled";
        health = "Warning";
        for (const Participant& p : participants)
        {
            if (!p.answered)
            {
                conditions.push_back(
                    condition("Warning", unansweredCondition(p)));
            }
            else if (p.state == "Running" && !p.connected)
            {
                conditions.push_back(
                    condition("Warning", unconnectedCondition(p)));
            }
            else if (p.state == "Stopped" && running > 0)
            {
                conditions.push_back(condition("Warning", stoppedCondition(p)));
            }
        }
    }
    else if (running == total)
    {
        state = "Enabled";
        health = "OK";
    }
    else if (disabled == total)
    {
        state = "Disabled";
        health = "OK";
    }
    else if (startingUp > 0)
    {
        state = "Starting";
        health = "OK";
    }
    else
    {
        // all Stopped, with a Reason the PDI does not give to a Stopped
        // participant: say so rather than hide it
        state = "Disabled";
        health = "Warning";
        for (const Participant& p : participants)
        {
            if (p.reason != "Disabled")
            {
                conditions.push_back(condition("Warning", stoppedCondition(p)));
            }
        }
    }
    nlohmann::json status;
    status["State"] = state;
    status["Health"] = health;
    status["Conditions"] = std::move(conditions);
    return status;
}

// ---- GET: compose Status from every participant ---------------------------

struct StatusCollect
{
    std::shared_ptr<bmcweb::AsyncResp> asyncResp;
    std::vector<Participant> participants;
    size_t pending = 0;

    void finish()
    {
        asyncResp->res.jsonValue["Status"] = composeStatus(participants);
    }
};

inline void afterParticipantProperties(
    const std::shared_ptr<StatusCollect>& c, size_t index,
    const boost::system::error_code& ec,
    const dbus::utility::DBusPropertiesMap& properties)
{
    if (ec)
    {
        // The object vanished or its service hung between the mapper reply
        // and the read: a "not answering" Warning Condition for it, never
        // an error for the whole resource.
        BMCWEB_LOG_WARNING("NST participant {} {} did not answer: {}",
                           c->participants[index].service,
                           c->participants[index].path, ec);
    }
    else
    {
        unpackParticipant(properties, c->participants[index]);
    }
    if (--c->pending == 0)
    {
        c->finish();
    }
}

inline void afterParticipantSubTree(
    const std::shared_ptr<StatusCollect>& c,
    const boost::system::error_code& ec,
    const dbus::utility::MapperGetSubTreeResponse& subtree)
{
    if (ec && ec != boost::system::errc::io_error)
    {
        BMCWEB_LOG_ERROR("NST participant lookup failed: {}", ec);
        // The settings part of the resource is already in the response;
        // Status says what is known: nothing.
    }
    c->participants = participantObjectsOf(subtree);
    if (c->participants.empty())
    {
        c->finish();
        return;
    }
    c->pending = c->participants.size();
    for (size_t i = 0; i < c->participants.size(); ++i)
    {
        dbus::utility::getAllProperties(
            c->participants[i].service, c->participants[i].path,
            participantIface,
            std::bind_front(afterParticipantProperties, c, i));
    }
}

/** Add Status to the NST resource being composed in asyncResp. */
inline void addStatus(const std::shared_ptr<bmcweb::AsyncResp>& asyncResp)
{
    auto c = std::make_shared<StatusCollect>();
    c->asyncResp = asyncResp;
    dbus::utility::getSubTree("/", 0, participantInterfaces,
                              std::bind_front(afterParticipantSubTree, c));
}

} // namespace nvidia_nst_status
} // namespace redfish
