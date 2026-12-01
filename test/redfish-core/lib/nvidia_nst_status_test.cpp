/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES.
 * All rights reserved. SPDX-License-Identifier: Apache-2.0
 */
#include "dbus_utility.hpp"
#include "nvidia_nst_status.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace redfish::nvidia_nst_status
{
namespace
{

/** A participant as GetAll filled it: Running ones are Connected unless a
 *  test says otherwise. */
Participant make(const std::string& role, const std::string& state,
                 const std::string& reason = "",
                 const std::string& service = "svc")
{
    Participant p;
    p.service = service;
    p.path = "/xyz/openbmc_project/telemetry/nst/participant";
    p.role = role;
    p.state = state;
    p.reason = reason;
    p.connected = state == "Running";
    p.answered = true;
    return p;
}

/** The same with the Name every participant publishes. */
Participant named(const std::string& name, const std::string& role,
                  const std::string& state, const std::string& reason = "")
{
    Participant p = make(role, state, reason, "svc-" + name);
    p.name = name;
    return p;
}

/** The HMC's two producers, both in the given state and reason. */
std::vector<Participant> producers(const std::string& state,
                                   const std::string& reason = "")
{
    return {named("nsmd", "Producer", state, reason),
            named("pldmd", "Producer", state, reason)};
}

void expectNoConditions(const nlohmann::json& status, const char* state,
                        const char* health)
{
    EXPECT_EQ(status["State"], state);
    EXPECT_EQ(status["Health"], health);
    ASSERT_TRUE(status["Conditions"].is_array());
    EXPECT_TRUE(status["Conditions"].empty());
}

void expectCondition(const nlohmann::json& cond, const char* severity,
                     const std::string& text)
{
    EXPECT_EQ(cond["Severity"], severity);
    EXPECT_EQ(cond["MessageId"],
              std::string("ResourceEvent.1.3.ResourceStatusChanged") +
                  severity);
    EXPECT_EQ(cond["Message"], text);
}

TEST(NstStatusEnum, LastMemberOfTheDottedValue)
{
    EXPECT_EQ(enumMember("com.nvidia.Telemetry.Nst.Participant.State.Running"),
              "Running");
    EXPECT_EQ(enumMember("com.nvidia.Telemetry.Nst.Participant.Role.Gateway"),
              "Gateway");
    EXPECT_EQ(enumMember("Stopped"), "Stopped");
    EXPECT_EQ(
        enumMember("com.nvidia.Telemetry.Nst.Participant.Reason.Disabled"),
        "Disabled");
}

TEST(NstStatusDiscovery, EveryServiceAndPathOfTheSubtreeIsAParticipant)
{
    // Three services, two paths: a gateway on its own path, two producers on
    // the same path (each on its own service). Nothing about the names is
    // assumed; a fourth service tomorrow is one more row.
    dbus::utility::MapperGetSubTreeResponse subtree = {
        {"/xyz/openbmc_project/telemetry/nst_gateway",
         {{"xyz.openbmc_project.Telemetry.NstGateway", {participantIface}}}},
        {"/xyz/openbmc_project/telemetry/nst/participant",
         {{"xyz.openbmc_project.NSM", {participantIface}},
          {"xyz.openbmc_project.PLDM", {participantIface}}}},
    };
    const auto participants = participantObjectsOf(subtree);
    ASSERT_EQ(participants.size(), 3U);
    EXPECT_EQ(participants[0].service,
              "xyz.openbmc_project.Telemetry.NstGateway");
    EXPECT_EQ(participants[1].service, "xyz.openbmc_project.NSM");
    EXPECT_EQ(participants[2].service, "xyz.openbmc_project.PLDM");
    EXPECT_EQ(participants[1].path, participants[2].path);
    for (const auto& p : participants)
    {
        EXPECT_FALSE(p.answered);
    }
}

TEST(NstStatusDiscovery, GetAllFillsTheFiveProperties)
{
    // The trimmed interface: Name, Role, State, Reason, Connected, with the
    // enumeration values as they arrive on the wire (full dotted names).
    Participant p;
    dbus::utility::DBusPropertiesMap props = {
        {"Name", std::string("nsmd")},
        {"Role",
         std::string("com.nvidia.Telemetry.Nst.Participant.Role.Producer")},
        {"State",
         std::string("com.nvidia.Telemetry.Nst.Participant.State.Running")},
        {"Reason",
         std::string("com.nvidia.Telemetry.Nst.Participant.Reason.None")},
        {"Connected", false},
    };
    unpackParticipant(props, p);
    EXPECT_TRUE(p.answered);
    EXPECT_EQ(p.name, "nsmd");
    EXPECT_EQ(p.role, "Producer");
    EXPECT_EQ(p.state, "Running");
    EXPECT_EQ(p.reason, "None");
    EXPECT_FALSE(p.connected);
}

TEST(NstStatusDiscovery, EnumValuesUnpackWithAndWithoutTheDottedPrefix)
{
    Participant dotted;
    unpackParticipant(
        {{"Name", std::string("gateway")},
         {"Role",
          std::string("com.nvidia.Telemetry.Nst.Participant.Role.Gateway")},
         {"State",
          std::string("com.nvidia.Telemetry.Nst.Participant.State.Stopped")},
         {"Reason",
          std::string("com.nvidia.Telemetry.Nst.Participant.Reason.Disabled")},
         {"Connected", false}},
        dotted);
    Participant plain;
    unpackParticipant({{"Name", std::string("gateway")},
                       {"Role", std::string("Gateway")},
                       {"State", std::string("Stopped")},
                       {"Reason", std::string("Disabled")},
                       {"Connected", false}},
                      plain);
    EXPECT_EQ(dotted.role, plain.role);
    EXPECT_EQ(dotted.state, plain.state);
    EXPECT_EQ(dotted.reason, plain.reason);
    EXPECT_EQ(dotted.state, "Stopped");
    EXPECT_EQ(dotted.reason, "Disabled");

    // a wrong type leaves the default
    Participant wrong;
    unpackParticipant(
        {{"State", uint64_t{1}}, {"Connected", std::string("yes")}}, wrong);
    EXPECT_TRUE(wrong.answered);
    EXPECT_TRUE(wrong.state.empty());
    EXPECT_FALSE(wrong.connected);
}

TEST(NstStatusDiscovery, OnlyTheFivePropertiesAreReadOthersAreIgnored)
{
    // An older participant that still publishes free text or a counter:
    // neither is read, neither is needed, the composition is the same with
    // and without them.
    Participant withExtras;
    unpackParticipant(
        {{"Name", std::string("gateway")},
         {"Role", std::string("Gateway")},
         {"State", std::string("Running")},
         {"Reason", std::string("None")},
         {"Connected", false},
         {"Message", std::string("egress not connected, retrying")},
         {"Generation", uint64_t{7}}},
        withExtras);
    Participant without;
    unpackParticipant({{"Name", std::string("gateway")},
                       {"Role", std::string("Gateway")},
                       {"State", std::string("Running")},
                       {"Reason", std::string("None")},
                       {"Connected", false}},
                      without);
    EXPECT_EQ(composeStatus({withExtras}), composeStatus({without}));
    EXPECT_EQ(composeStatus({withExtras})["Conditions"][0]["Message"],
              "gateway: Running, not connected");

    // the five alone are enough: a participant without Name falls back to
    // Role and service, nothing else is required
    Participant bare;
    bare.service = "svc";
    unpackParticipant({{"Role", std::string("Producer")},
                       {"State", std::string("Failed")},
                       {"Reason", std::string("LibraryLost")},
                       {"Connected", false}},
                      bare);
    EXPECT_EQ(failedCondition(bare), "Producer (svc): Failed, LibraryLost");
}

TEST(NstStatusCondition, OneFixedSentencePerReasonWithTheNameAsArgument)
{
    // No free text from D-Bus ever reaches a Condition: the text is the
    // Name, the State word and the short Reason enumeration.
    EXPECT_EQ(failedCondition(
                  named("pldmd", "Producer", "Failed", "TransportNotAllowed")),
              "pldmd: Failed, TransportNotAllowed");
    EXPECT_EQ(failedCondition(
                  named("gateway", "Gateway", "Failed", "IngressUnavailable")),
              "gateway: Failed, IngressUnavailable");
    EXPECT_EQ(failedCondition(
                  named("nsmd", "Producer", "Failed", "InvalidConfiguration")),
              "nsmd: Failed, InvalidConfiguration");
    EXPECT_EQ(
        failedCondition(named("nsmd", "Producer", "Failed", "LibraryLost")),
        "nsmd: Failed, LibraryLost");
    EXPECT_EQ(
        stoppedCondition(named("pldmd", "Producer", "Stopped", "Disabled")),
        "pldmd: Stopped, Disabled");
    EXPECT_EQ(stoppedCondition(
                  named("pldmd", "Producer", "Stopped", "SettingsNotRead")),
              "pldmd: Stopped, SettingsNotRead");
    EXPECT_EQ(stoppedCondition(
                  named("pldmd", "Producer", "Stopped", "LibraryNotReady")),
              "pldmd: Stopped, LibraryNotReady");
    auto g = named("gateway", "Gateway", "Running");
    g.connected = false;
    EXPECT_EQ(unconnectedCondition(g), "gateway: Running, not connected");
    // without a Name (an older participant): Role and service
    EXPECT_EQ(stoppedCondition(make("Gateway", "Stopped", "Disabled")),
              "Gateway (svc): Stopped, Disabled");
    // no Reason given at all: written as None
    EXPECT_EQ(failedCondition(named("nsmd", "Producer", "Failed")),
              "nsmd: Failed, None");
}

// ---- the composition table, one test per row -----------------------------

TEST(NstStatusCompose, Row1NoParticipantIsUnavailableOfflineWarning)
{
    // No object found: the daemons are down (every participant publishes
    // its object from daemon start). No Condition: the State says it.
    expectNoConditions(composeStatus({}), "UnavailableOffline", "Warning");
}

TEST(NstStatusCompose, Row2AnyFailedIsEnabledCriticalOnePerFailed)
{
    // BMC: the gateway could not bind its ingress
    const auto bmc = composeStatus(
        {named("gateway", "Gateway", "Failed", "IngressUnavailable")});
    EXPECT_EQ(bmc["State"], "Enabled");
    EXPECT_EQ(bmc["Health"], "Critical");
    ASSERT_EQ(bmc["Conditions"].size(), 1U);
    expectCondition(bmc["Conditions"][0], "Critical",
                    "gateway: Failed, IngressUnavailable");

    // HMC: one producer Failed beside one Running: the Failed one wins the
    // row, and only it gets a Condition
    const auto hmc = composeStatus(
        {named("nsmd", "Producer", "Running"),
         named("pldmd", "Producer", "Failed", "TransportNotAllowed")});
    EXPECT_EQ(hmc["State"], "Enabled");
    EXPECT_EQ(hmc["Health"], "Critical");
    ASSERT_EQ(hmc["Conditions"].size(), 1U);
    expectCondition(hmc["Conditions"][0], "Critical",
                    "pldmd: Failed, TransportNotAllowed");

    // both Failed: one Condition each, in participant order
    const auto both = composeStatus(producers("Failed", "LibraryLost"));
    EXPECT_EQ(both["Health"], "Critical");
    ASSERT_EQ(both["Conditions"].size(), 2U);
    expectCondition(both["Conditions"][0], "Critical",
                    "nsmd: Failed, LibraryLost");
    expectCondition(both["Conditions"][1], "Critical",
                    "pldmd: Failed, LibraryLost");
}

TEST(NstStatusCompose, Row2FailedOutranksNotConnectedAndStopped)
{
    // Critical names the Failed ones only; a Stopped or an unconnected
    // participant beside them adds no Condition
    auto nsmd = named("nsmd", "Producer", "Running");
    nsmd.connected = false;
    const auto status = composeStatus(
        {nsmd, named("pldmd", "Producer", "Failed", "InvalidConfiguration")});
    EXPECT_EQ(status["Health"], "Critical");
    ASSERT_EQ(status["Conditions"].size(), 1U);
    expectCondition(status["Conditions"][0], "Critical",
                    "pldmd: Failed, InvalidConfiguration");

    const auto mixed = composeStatus(
        {named("nsmd", "Producer", "Stopped", "Disabled"),
         named("pldmd", "Producer", "Failed", "InvalidConfiguration")});
    EXPECT_EQ(mixed["State"], "Enabled");
    EXPECT_EQ(mixed["Health"], "Critical");
    ASSERT_EQ(mixed["Conditions"].size(), 1U);
}

TEST(NstStatusCompose, Row4RunningNotConnectedIsEnabledWarning)
{
    // BMC: the gateway runs, the collector is not reachable yet
    auto gateway = named("gateway", "Gateway", "Running");
    gateway.connected = false;
    const auto bmc = composeStatus({gateway});
    EXPECT_EQ(bmc["State"], "Enabled");
    EXPECT_EQ(bmc["Health"], "Warning");
    ASSERT_EQ(bmc["Conditions"].size(), 1U);
    expectCondition(bmc["Conditions"][0], "Warning",
                    "gateway: Running, not connected");

    // HMC: both producers run, neither reaches the gateway ingress: one
    // Condition each
    auto ps = producers("Running");
    ps[0].connected = false;
    ps[1].connected = false;
    const auto hmc = composeStatus(ps);
    EXPECT_EQ(hmc["Health"], "Warning");
    ASSERT_EQ(hmc["Conditions"].size(), 2U);
    expectCondition(hmc["Conditions"][0], "Warning",
                    "nsmd: Running, not connected");
    expectCondition(hmc["Conditions"][1], "Warning",
                    "pldmd: Running, not connected");

    // one of two: only that one
    ps[1].connected = true;
    const auto one = composeStatus(ps);
    ASSERT_EQ(one["Conditions"].size(), 1U);
    EXPECT_EQ(one["Conditions"][0]["Message"], "nsmd: Running, not connected");
}

TEST(NstStatusCompose, Row4RunningAndStoppedMixedIsEnabledWarning)
{
    // HMC: nsmd streams, pldmd is still Stopped: one Condition for pldmd
    const auto status = composeStatus(
        {named("nsmd", "Producer", "Running"),
         named("pldmd", "Producer", "Stopped", "LibraryNotReady")});
    EXPECT_EQ(status["State"], "Enabled");
    EXPECT_EQ(status["Health"], "Warning");
    ASSERT_EQ(status["Conditions"].size(), 1U);
    expectCondition(status["Conditions"][0], "Warning",
                    "pldmd: Stopped, LibraryNotReady");

    // a Stopped one and an unconnected Running one: both named
    auto nsmd = named("nsmd", "Producer", "Running");
    nsmd.connected = false;
    const auto both = composeStatus(
        {nsmd, named("pldmd", "Producer", "Stopped", "Disabled")});
    EXPECT_EQ(both["Health"], "Warning");
    ASSERT_EQ(both["Conditions"].size(), 2U);
    expectCondition(both["Conditions"][0], "Warning",
                    "nsmd: Running, not connected");
    expectCondition(both["Conditions"][1], "Warning",
                    "pldmd: Stopped, Disabled");
}

TEST(NstStatusCompose, Row5AllRunningAndConnectedIsEnabledOk)
{
    expectNoConditions(composeStatus({named("gateway", "Gateway", "Running")}),
                       "Enabled", "OK");
    expectNoConditions(composeStatus(producers("Running")), "Enabled", "OK");
}

TEST(NstStatusCompose, Row6AllStoppedDisabledIsDisabledOk)
{
    // the operator has not enabled streaming on this controller
    expectNoConditions(
        composeStatus({named("gateway", "Gateway", "Stopped", "Disabled")}),
        "Disabled", "OK");
    expectNoConditions(composeStatus(producers("Stopped", "Disabled")),
                       "Disabled", "OK");
}

TEST(NstStatusCompose, Row7AllStoppedNotYetSettledIsStartingOk)
{
    // the daemons are up but have not read the settings or created the
    // library yet: Starting, no Condition (it settles by itself)
    expectNoConditions(composeStatus({named("gateway", "Gateway", "Stopped",
                                            "SettingsNotRead")}),
                       "Starting", "OK");
    expectNoConditions(composeStatus(producers("Stopped", "LibraryNotReady")),
                       "Starting", "OK");
    // one Disabled and one not yet settled: Starting (any not-yet-settled
    // participant wins over Disabled)
    expectNoConditions(
        composeStatus(
            {named("nsmd", "Producer", "Stopped", "Disabled"),
             named("pldmd", "Producer", "Stopped", "SettingsNotRead")}),
        "Starting", "OK");
}

TEST(NstStatusCompose, AllStoppedWithAReasonOutsideTheVocabularyIsNamed)
{
    // The PDI gives a Stopped participant Disabled, SettingsNotRead or
    // LibraryNotReady only. Anything else is not hidden: Disabled/Warning
    // with one Condition per such participant.
    const auto status = composeStatus(
        {named("nsmd", "Producer", "Stopped", "Disabled"),
         named("pldmd", "Producer", "Stopped", "InvalidConfiguration")});
    EXPECT_EQ(status["State"], "Disabled");
    EXPECT_EQ(status["Health"], "Warning");
    ASSERT_EQ(status["Conditions"].size(), 1U);
    expectCondition(status["Conditions"][0], "Warning",
                    "pldmd: Stopped, InvalidConfiguration");
}

TEST(NstStatusCompose, UnknownStateCountsAsFailed)
{
    const auto status =
        composeStatus({named("nsmd", "Producer", "Paused", "None")});
    EXPECT_EQ(status["Health"], "Critical");
    ASSERT_EQ(status["Conditions"].size(), 1U);
    EXPECT_EQ(status["Conditions"][0]["Message"], "nsmd: Failed, None");
}

TEST(NstStatusCompose, Row3UnansweredParticipantIsAWarning)
{
    // A participant the mapper listed whose GetAll failed is a hung daemon:
    // never left out. Its label is the last path segment and the service,
    // since no Name could be read.
    Participant silent;
    silent.service = "xyz.openbmc_project.Telemetry.NstGateway";
    silent.path = "/xyz/openbmc_project/telemetry/nst_gateway";
    EXPECT_EQ(unansweredCondition(silent),
              "nst_gateway (xyz.openbmc_project.Telemetry.NstGateway): "
              "not answering");

    // BMC: the gateway alone, not answering
    const auto bmc = composeStatus({silent});
    EXPECT_EQ(bmc["State"], "Enabled");
    EXPECT_EQ(bmc["Health"], "Warning");
    ASSERT_EQ(bmc["Conditions"].size(), 1U);
    expectCondition(bmc["Conditions"][0], "Warning",
                    "nst_gateway (xyz.openbmc_project.Telemetry.NstGateway): "
                    "not answering");

    // HMC: nsmd Running and Connected, pldmd not answering: one Condition
    Participant pldmd;
    pldmd.service = "xyz.openbmc_project.PLDM";
    pldmd.path = "/xyz/openbmc_project/telemetry/nst/participant";
    const auto hmc =
        composeStatus({named("nsmd", "Producer", "Running"), pldmd});
    EXPECT_EQ(hmc["State"], "Enabled");
    EXPECT_EQ(hmc["Health"], "Warning");
    ASSERT_EQ(hmc["Conditions"].size(), 1U);
    expectCondition(hmc["Conditions"][0], "Warning",
                    "participant (xyz.openbmc_project.PLDM): not answering");

    // a Failed participant elsewhere still wins: Critical, named Failed only
    const auto critical = composeStatus(
        {named("nsmd", "Producer", "Failed", "LibraryLost"), pldmd});
    EXPECT_EQ(critical["Health"], "Critical");
    ASSERT_EQ(critical["Conditions"].size(), 1U);
    EXPECT_EQ(critical["Conditions"][0]["Message"],
              "nsmd: Failed, LibraryLost");

    // the all-Stopped rows need every participant answered: Stopped
    // Disabled beside a silent one is Warning, not Disabled/OK
    const auto idle = composeStatus(
        {named("nsmd", "Producer", "Stopped", "Disabled"), pldmd});
    EXPECT_EQ(idle["State"], "Enabled");
    EXPECT_EQ(idle["Health"], "Warning");
    ASSERT_EQ(idle["Conditions"].size(), 1U);
    EXPECT_EQ(idle["Conditions"][0]["Message"],
              "participant (xyz.openbmc_project.PLDM): not answering");

    // with a Name read earlier the label is the Name
    auto namedSilent = named("pldmd", "Producer", "Running");
    namedSilent.answered = false;
    EXPECT_EQ(unansweredCondition(namedSilent), "pldmd: not answering");
}

TEST(NstStatusCompose, DoesNotDependOnRoleOrOrder)
{
    // the same set in two orders and with the roles swapped: same State and
    // Health, Conditions in participant order
    auto a = named("a", "Gateway", "Running");
    auto b = named("b", "Producer", "Stopped", "Disabled");
    const auto ab = composeStatus({a, b});
    const auto ba = composeStatus({b, a});
    EXPECT_EQ(ab["State"], ba["State"]);
    EXPECT_EQ(ab["Health"], ba["Health"]);
    EXPECT_EQ(ab["Conditions"], ba["Conditions"]);
    a.role = "Producer";
    b.role = "Gateway";
    EXPECT_EQ(composeStatus({a, b}), ab);
}

} // namespace
} // namespace redfish::nvidia_nst_status
