/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION &
 * AFFILIATES. All rights reserved. SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include "async_resp.hpp"
#include "dbus_utility.hpp"
#include "error_messages.hpp"
#include "generated/enums/port.hpp"
#include "generated/enums/resource.hpp"
#include "logging.hpp"
#include "utils/dbus_utils.hpp"
#include "utils/redfish_response_utils.hpp"

#include <boost/system/error_code.hpp>
#include <nlohmann/json.hpp>
#include <sdbusplus/unpack_properties.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

/*
 * Port.SFP for NetworkAdapter ports. The transceiver module of a port is
 * described by two D-Bus objects reached through associations of the
 * inventory port object:
 *
 *   <port>/hosting         -> transceiver object (nsmd): always
 *                             xyz.openbmc_project.Inventory.Item and
 *                             xyz.openbmc_project.State.Decorator.Availability;
 *                             the identity interfaces
 *                             xyz.openbmc_project.Inventory.Decorator.Asset,
 *                             xyz.openbmc_project.Inventory.Decorator.Revision,
 *                             xyz.openbmc_project.Inventory.Item.Transceiver
 *                             only while it can report an identity
 *   <port>/module_presence -> presence object (pldmd):
 *                             xyz.openbmc_project.State.PresenceState,
 *                             xyz.openbmc_project.State.Decorator.Availability
 *
 * Each object has its own Available flag. On the transceiver object it tells
 * whether the identity held is confirmed for the module in the cage; on the
 * presence object, whether the presence reading counts.
 *
 * Three things are expected of the producers. The port path given to
 * populatePortSFP() is the inventory port object that the transceiver object
 * names with its hosted_by association. Each of the two associations has one
 * endpoint; the first is used. And no other interface of the transceiver
 * object or of the presence object defines a property with one of the names
 * read here: the properties of an object are read in one call and picked by
 * name.
 *
 * The rendering rules are documented on renderPortSFP().
 */

namespace redfish
{
namespace port_sfp_utils
{

constexpr std::string_view itemInterface = "xyz.openbmc_project.Inventory.Item";
constexpr std::string_view presenceStateInterface =
    "xyz.openbmc_project.State.PresenceState";
constexpr std::string_view formFactorPrefix =
    "xyz.openbmc_project.Inventory.Item.Transceiver.FormFactor.";
constexpr std::string_view mediaTypePrefix =
    "xyz.openbmc_project.Inventory.Item.Transceiver.MediaType.";

/** Look up the D-Bus enum member of value (prefix stripped) in members. */
template <typename Enum, size_t N>
[[nodiscard]] std::optional<Enum> enumMemberFromDbus(
    std::string_view value, std::string_view prefix,
    const std::array<std::pair<std::string_view, Enum>, N>& members)
{
    if (!value.starts_with(prefix))
    {
        return std::nullopt;
    }
    const std::string_view member = value.substr(prefix.size());
    for (const auto& [dbusMember, redfishMember] : members)
    {
        if (member == dbusMember)
        {
            return redfishMember;
        }
    }
    return std::nullopt;
}

/**
 * Map an Inventory.Item.Transceiver.FormFactor value to the DMTF SFPType.
 * @return the SFPType; Invalid for a form factor without a DMTF equivalent;
 *         nullopt for Unknown and for a value that is not a member listed
 *         here.
 */
[[nodiscard]] inline std::optional<port::SFPType> sfpTypeFromDbus(
    std::string_view formFactor)
{
    constexpr std::array<std::pair<std::string_view, port::SFPType>, 15>
        sfpTypes{{
            {"QSFP28", port::SFPType::QSFP28},
            {"QSFPPlus", port::SFPType::QSFPPlus},
            {"SFPDD", port::SFPType::SFPDD},
            {"QSFPDD", port::SFPType::QSFPDD},
            {"OSFP", port::SFPType::OSFP},
            {"SFP28OrSFPPlus", port::SFPType::Invalid},
            {"QSA", port::SFPType::Invalid},
            {"Backplane", port::SFPType::Invalid},
            {"QSFPCMIS", port::SFPType::Invalid},
            {"ChipToChip", port::SFPType::Invalid},
            {"DSFP", port::SFPType::Invalid},
            {"QSFPSplitCable", port::SFPType::Invalid},
            {"CoPackagedOptics", port::SFPType::Invalid},
            {"OpticalEngine", port::SFPType::Invalid},
            {"ExternalLaserSource", port::SFPType::Invalid},
        }};
    return enumMemberFromDbus(formFactor, formFactorPrefix, sfpTypes);
}

/**
 * Map an Inventory.Item.Transceiver.MediaType value to the DMTF MediumType.
 * @return the MediumType; Invalid for ActiveCable, which names no medium;
 *         nullopt for Unknown and for a value that is not a member listed
 *         here.
 */
[[nodiscard]] inline std::optional<port::MediumType> mediumTypeFromDbus(
    std::string_view mediaType)
{
    constexpr std::array<std::pair<std::string_view, port::MediumType>, 7>
        mediumTypes{{
            {"Optical", port::MediumType::FiberOptic},
            {"CoPackagedOptics", port::MediumType::FiberOptic},
            {"OpticalEngine", port::MediumType::FiberOptic},
            {"ExternalLaserSource", port::MediumType::FiberOptic},
            {"PassiveCopper", port::MediumType::Copper},
            {"TwistedPair", port::MediumType::Copper},
            {"ActiveCable", port::MediumType::Invalid},
        }};
    return enumMemberFromDbus(mediaType, mediaTypePrefix, mediumTypes);
}

// Identity strings come from the module EEPROM: a value longer than every
// identity field of SFF-8472, SFF-8636 and CMIS, or containing control
// characters, is not rendered.
constexpr size_t maxIdentityValueLength = 64;

[[nodiscard]] inline bool identityValueValid(std::string_view value)
{
    if (value.size() > maxIdentityValueLength)
    {
        return false;
    }
    constexpr unsigned char firstPrintable = 0x20;
    constexpr unsigned char asciiDelete = 0x7F;
    return std::ranges::none_of(value, [](char c) {
        const auto byte = static_cast<unsigned char>(c);
        return byte < firstPrintable || byte == asciiDelete;
    });
}

/** Identity of the transceiver object; nullopt = interface not published. */
struct SFPIdentity
{
    std::optional<std::string> manufacturer; // Decorator.Asset
    std::optional<std::string> partNumber;   // Decorator.Asset
    std::optional<std::string> serialNumber; // Decorator.Asset
    std::optional<std::string> version;      // Decorator.Revision
    std::optional<std::string> dateCode;     // Item.Transceiver
    std::optional<std::string> formFactor;   // Item.Transceiver
    std::optional<std::string> mediaType;    // Item.Transceiver
    std::optional<bool> available;           // Decorator.Availability
};

/** Presence read from the presence object. */
struct SFPPresence
{
    std::optional<bool> presence;  // State.PresenceState
    std::optional<bool> available; // Decorator.Availability

    // A reading counts only while the presence object reports it available.
    [[nodiscard]] bool known() const
    {
        return available.value_or(false) && presence.has_value();
    }

    [[nodiscard]] bool absent() const
    {
        return known() && !presence.value_or(true);
    }
};

/** @return false on an unexpected D-Bus type (already logged). */
[[nodiscard]] inline bool parseSFPIdentity(
    const dbus::utility::DBusPropertiesMap& properties, SFPIdentity& identity)
{
    return sdbusplus::unpackPropertiesNoThrow(
        dbus_utils::UnpackErrorPrinter(), properties, "Manufacturer",
        identity.manufacturer, "PartNumber", identity.partNumber,
        "SerialNumber", identity.serialNumber, "Version", identity.version,
        "DateCode", identity.dateCode, "FormFactor", identity.formFactor,
        "MediaType", identity.mediaType, "Available", identity.available);
}

/** @return false on an unexpected D-Bus type (already logged). */
[[nodiscard]] inline bool parseSFPPresence(
    const dbus::utility::DBusPropertiesMap& properties, SFPPresence& presence)
{
    return sdbusplus::unpackPropertiesNoThrow(
        dbus_utils::UnpackErrorPrinter(), properties, "Presence",
        presence.presence, "Available", presence.available);
}

inline void setSFPMember(nlohmann::json::object_t& sfp, std::string_view name,
                         const std::optional<std::string>& value, bool withheld)
{
    if (!value)
    {
        // Identity interface not published: the member is omitted.
        return;
    }
    if (!withheld && *value == propertyNotSupported)
    {
        return;
    }
    nlohmann::json& member = sfp[std::string(name)];
    member = nullptr;
    if (withheld || value->empty())
    {
        return;
    }
    if (!identityValueValid(*value))
    {
        BMCWEB_LOG_DEBUG("Port.SFP: {} is not a printable identity value",
                         name);
        return;
    }
    member = *value;
}

// value is the result of sfpTypeFromDbus() or mediumTypeFromDbus() for a
// published D-Bus property.
template <typename Enum>
void setSFPEnumMember(nlohmann::json::object_t& sfp, std::string_view name,
                      const std::optional<Enum>& value, bool withheld)
{
    if (withheld)
    {
        sfp[std::string(name)] = nullptr;
        return;
    }
    if (!value)
    {
        return;
    }
    nlohmann::json& member = sfp[std::string(name)];
    if (*value == Enum::Invalid)
    {
        member = nullptr;
        return;
    }
    member = *value;
}

/**
 * @brief Render the Port.SFP object of a port that has a transceiver object.
 *
 * SFP.Status is Enabled/OK or Absent/Warning from the presence object and is
 * omitted while the presence reading is not available. An identity member
 * whose interface is not published is omitted: the producer cannot report an
 * identity, or has not determined yet whether it can. A published member
 * renders its value.
 *
 * Every published member renders null while the identity is withheld: while
 * the module is reported absent, and while it is reported present and the
 * transceiver object's Available flag is false, because the identity held is
 * then not confirmed for the module in the cage. While the presence is not
 * known the flag is not consulted, so the last identity stays visible while
 * the device cannot be reached.
 *
 * Otherwise a string member renders null for an empty value and for a value
 * that is not printable, and is omitted for the NOT_SUPPORTED marker. Type
 * and MediumType render null for a form factor or media class without a DMTF
 * equivalent, and are omitted for Unknown and for a D-Bus value this code
 * does not know.
 *
 * When nothing is reported the object is empty and finishPortSFP() does not
 * add it to the Port.
 */
[[nodiscard]] inline nlohmann::json::object_t renderPortSFP(
    const SFPIdentity& identity, const SFPPresence& presence)
{
    nlohmann::json::object_t sfp;

    if (presence.known())
    {
        nlohmann::json::object_t status;
        if (presence.absent())
        {
            status["State"] = resource::State::Absent;
            status["Health"] = resource::Health::Warning;
        }
        else
        {
            status["State"] = resource::State::Enabled;
            status["Health"] = resource::Health::OK;
        }
        sfp["Status"] = std::move(status);
    }

    const bool withheld =
        presence.absent() ||
        (presence.known() && !identity.available.value_or(true));
    setSFPMember(sfp, "Manufacturer", identity.manufacturer, withheld);
    setSFPMember(sfp, "PartNumber", identity.partNumber, withheld);
    setSFPMember(sfp, "SerialNumber", identity.serialNumber, withheld);
    setSFPMember(sfp, "Version", identity.version, withheld);
    setSFPMember(sfp, "DateCode", identity.dateCode, withheld);

    if (identity.formFactor)
    {
        setSFPEnumMember(sfp, "Type", sfpTypeFromDbus(*identity.formFactor),
                         withheld);
    }
    if (identity.mediaType)
    {
        setSFPEnumMember(sfp, "MediumType",
                         mediumTypeFromDbus(*identity.mediaType), withheld);
    }

    // SFP.ManagementInterfaceType exists from Port.v1_18_0 and is not
    // rendered while this handler reports Port.v1_14_0.

    return sfp;
}

/** State shared by the asynchronous steps of populatePortSFP(). */
struct SFPContext
{
    std::string portPath;
    std::string transceiverPath;
    SFPIdentity identity;
    SFPPresence presence;
};

// A missing association, object or interface is expected: debug level; any
// other D-Bus failure: warning level. Both omit the members instead of
// failing the Port GET.
inline void logSFPLookup(std::string_view what, const std::string& path,
                         const boost::system::error_code& ec)
{
    if (ec && !isObjectMapperNotFound(ec))
    {
        BMCWEB_LOG_WARNING("Port.SFP: {} lookup failed for {}: {}", what, path,
                           ec);
        return;
    }
    BMCWEB_LOG_DEBUG("Port.SFP: no {} for {}", what, path);
}

inline void finishPortSFP(const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
                          const std::shared_ptr<SFPContext>& ctx)
{
    nlohmann::json::object_t sfp = renderPortSFP(ctx->identity, ctx->presence);
    if (sfp.empty())
    {
        // Neither presence nor identity is reported: an empty object tells a
        // client nothing, so the Port gets no SFP member.
        return;
    }
    asyncResp->res.jsonValue["SFP"] = std::move(sfp);
}

inline void afterGetPresenceProperties(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::shared_ptr<SFPContext>& ctx, const boost::system::error_code& ec,
    const dbus::utility::DBusPropertiesMap& properties)
{
    if (ec)
    {
        // Presence unknown: Status is omitted, identity as published.
        logSFPLookup("presence properties", ctx->portPath, ec);
        finishPortSFP(asyncResp, ctx);
        return;
    }
    if (!parseSFPPresence(properties, ctx->presence))
    {
        messages::internalError(asyncResp->res);
        return;
    }
    finishPortSFP(asyncResp, ctx);
}

inline void afterGetPresenceObject(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::shared_ptr<SFPContext>& ctx, const std::string& presencePath,
    const boost::system::error_code& ec,
    const dbus::utility::MapperGetObject& object)
{
    if (ec || object.empty())
    {
        logSFPLookup("State.PresenceState service", presencePath, ec);
        finishPortSFP(asyncResp, ctx);
        return;
    }
    // GetAll("") returns the properties of every interface in one round trip.
    dbus::utility::getAllProperties(
        object.front().first, presencePath, "",
        std::bind_front(afterGetPresenceProperties, asyncResp, ctx));
}

inline void afterGetPresenceEndpoints(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::shared_ptr<SFPContext>& ctx, const boost::system::error_code& ec,
    const dbus::utility::MapperEndPoints& endpoints)
{
    if (ec || endpoints.empty())
    {
        logSFPLookup("module_presence association", ctx->portPath, ec);
        finishPortSFP(asyncResp, ctx);
        return;
    }
    const std::string& presencePath = endpoints.front();
    dbus::utility::getDbusObjectReportNotFound(
        presencePath, std::array<std::string_view, 1>{presenceStateInterface},
        std::bind_front(afterGetPresenceObject, asyncResp, ctx, presencePath));
}

/**
 * Take the identity from the properties of the transceiver object.
 * @return false when the Port GET has failed on an unexpected D-Bus type.
 */
[[nodiscard]] inline bool readSFPIdentity(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::shared_ptr<SFPContext>& ctx, const boost::system::error_code& ec,
    const dbus::utility::DBusPropertiesMap& properties)
{
    if (ec)
    {
        // The identity members are omitted. Status needs the presence object
        // only, so the lookup goes on.
        logSFPLookup("transceiver properties", ctx->transceiverPath, ec);
        return true;
    }
    if (!parseSFPIdentity(properties, ctx->identity))
    {
        messages::internalError(asyncResp->res);
        return false;
    }
    return true;
}

inline void lookUpPresence(const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
                           const std::shared_ptr<SFPContext>& ctx)
{
    dbus::utility::getAssociationEndPoints(
        ctx->portPath + "/module_presence",
        std::bind_front(afterGetPresenceEndpoints, asyncResp, ctx));
}

inline void afterGetTransceiverProperties(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::shared_ptr<SFPContext>& ctx, const boost::system::error_code& ec,
    const dbus::utility::DBusPropertiesMap& properties)
{
    if (!readSFPIdentity(asyncResp, ctx, ec, properties))
    {
        return;
    }
    lookUpPresence(asyncResp, ctx);
}

/** What the mapper's answer for the transceiver object means for the SFP. */
enum class TransceiverObjectLookup
{
    found,    // its properties are read
    noObject, // the port has no transceiver object: no SFP member
    failed,   // identity not readable: its members are omitted
};

[[nodiscard]] inline TransceiverObjectLookup classifyTransceiverObjectLookup(
    const SFPContext& ctx, const boost::system::error_code& ec,
    const dbus::utility::MapperGetObject& object)
{
    if (!ec && !object.empty())
    {
        return TransceiverObjectLookup::found;
    }
    logSFPLookup("Inventory.Item service", ctx.transceiverPath, ec);
    if (ec && !isObjectMapperNotFound(ec))
    {
        return TransceiverObjectLookup::failed;
    }
    return TransceiverObjectLookup::noObject;
}

inline void afterGetTransceiverObject(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::shared_ptr<SFPContext>& ctx, const boost::system::error_code& ec,
    const dbus::utility::MapperGetObject& object)
{
    const TransceiverObjectLookup lookup =
        classifyTransceiverObjectLookup(*ctx, ec, object);
    if (lookup == TransceiverObjectLookup::noObject)
    {
        return;
    }
    if (lookup == TransceiverObjectLookup::failed)
    {
        // As after a failed property read: Status needs the presence object
        // only.
        lookUpPresence(asyncResp, ctx);
        return;
    }
    // GetAll(""): identity interfaces that are absent contribute nothing.
    dbus::utility::getAllProperties(
        object.front().first, ctx->transceiverPath, "",
        std::bind_front(afterGetTransceiverProperties, asyncResp, ctx));
}

inline void afterGetTransceiverEndpoints(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& portPath, const boost::system::error_code& ec,
    const dbus::utility::MapperEndPoints& endpoints)
{
    if (ec || endpoints.empty())
    {
        // No transceiver object: the Port has no SFP member at all.
        logSFPLookup("hosting association", portPath, ec);
        return;
    }
    std::shared_ptr<SFPContext> ctx = std::make_shared<SFPContext>();
    ctx->portPath = portPath;
    ctx->transceiverPath = endpoints.front();
    dbus::utility::getDbusObjectReportNotFound(
        ctx->transceiverPath, std::array<std::string_view, 1>{itemInterface},
        std::bind_front(afterGetTransceiverObject, asyncResp, ctx));
}

/**
 * Populate Port.SFP for the inventory port object at portPath. A wrong D-Bus
 * type is the only failure that fails the Port GET.
 */
inline void populatePortSFP(const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
                            const std::string& portPath)
{
    dbus::utility::getAssociationEndPoints(
        portPath + "/hosting",
        std::bind_front(afterGetTransceiverEndpoints, asyncResp, portPath));
}

} // namespace port_sfp_utils
} // namespace redfish
