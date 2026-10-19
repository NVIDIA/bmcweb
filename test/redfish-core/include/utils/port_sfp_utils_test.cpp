// SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES.
// All rights reserved. SPDX-License-Identifier: Apache-2.0

#include "async_resp.hpp"
#include "dbus_singleton.hpp"
#include "dbus_utility.hpp"
#include "generated/enums/port.hpp"
#include "utils/port_sfp_utils.hpp"
#include "utils/redfish_response_utils.hpp"

#include <asm-generic/errno.h>

#include <boost/asio/io_context.hpp>
#include <boost/beast/http/status.hpp>
#include <boost/system/error_code.hpp>
#include <nlohmann/json.hpp>
#include <sdbusplus/asio/connection.hpp>

#include <array>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include <gtest/gtest.h>

namespace redfish::port_sfp_utils
{
namespace
{

constexpr std::array<std::string_view, 7> identityMembers{
    "Manufacturer", "PartNumber", "SerialNumber", "Version",
    "DateCode",     "Type",       "MediumType"};

constexpr std::array<std::string_view, 10> formFactorsWithoutEquivalent{
    "SFP28OrSFPPlus", "QSA",
    "Backplane",      "QSFPCMIS",
    "ChipToChip",     "DSFP",
    "QSFPSplitCable", "CoPackagedOptics",
    "OpticalEngine",  "ExternalLaserSource"};

constexpr const char* portPath =
    "/xyz/openbmc_project/inventory/system/chassis/NIC_0/Ports/Port_0";

std::string formFactor(std::string_view member)
{
    return std::string(formFactorPrefix) + std::string(member);
}

std::string mediaType(std::string_view member)
{
    return std::string(mediaTypePrefix) + std::string(member);
}

SFPIdentity fullIdentity()
{
    SFPIdentity identity;
    identity.manufacturer = "VENDOR";
    identity.partNumber = "PN-1";
    identity.serialNumber = "SN-1";
    identity.version = "A1";
    identity.dateCode = "240115";
    identity.formFactor = formFactor("QSFP28");
    identity.mediaType = mediaType("Optical");
    return identity;
}

SFPPresence presenceOf(std::optional<bool> presence,
                       std::optional<bool> available)
{
    SFPPresence result;
    result.presence = presence;
    result.available = available;
    return result;
}

boost::system::error_code errorCode(int value)
{
    return {value, boost::system::generic_category()};
}

std::shared_ptr<SFPContext> contextWithIdentity()
{
    std::shared_ptr<SFPContext> ctx = std::make_shared<SFPContext>();
    ctx->portPath = portPath;
    ctx->transceiverPath = std::string(portPath) + "/Transceiver";
    ctx->identity = fullIdentity();
    return ctx;
}

void expectIdentityValues(nlohmann::json& sfp)
{
    EXPECT_EQ(sfp["Manufacturer"], "VENDOR");
    EXPECT_EQ(sfp["PartNumber"], "PN-1");
    EXPECT_EQ(sfp["SerialNumber"], "SN-1");
    EXPECT_EQ(sfp["Version"], "A1");
    EXPECT_EQ(sfp["DateCode"], "240115");
    EXPECT_EQ(sfp["Type"], "QSFP28");
    EXPECT_EQ(sfp["MediumType"], "FiberOptic");
}

void expectIdentityNull(nlohmann::json& sfp)
{
    for (std::string_view member : identityMembers)
    {
        const std::string key(member);
        ASSERT_TRUE(sfp.contains(key)) << key;
        EXPECT_TRUE(sfp[key].is_null()) << key;
    }
}

void expectNoIdentity(const nlohmann::json& sfp)
{
    for (std::string_view member : identityMembers)
    {
        EXPECT_FALSE(sfp.contains(std::string(member))) << member;
    }
}

TEST(SFPTypeFromDbus, MappedFormFactors)
{
    EXPECT_EQ(sfpTypeFromDbus(formFactor("QSFP28")), port::SFPType::QSFP28);
    EXPECT_EQ(sfpTypeFromDbus(formFactor("QSFPPlus")), port::SFPType::QSFPPlus);
    EXPECT_EQ(sfpTypeFromDbus(formFactor("SFPDD")), port::SFPType::SFPDD);
    EXPECT_EQ(sfpTypeFromDbus(formFactor("QSFPDD")), port::SFPType::QSFPDD);
    EXPECT_EQ(sfpTypeFromDbus(formFactor("OSFP")), port::SFPType::OSFP);
}

TEST(SFPTypeFromDbus, FormFactorsWithoutEquivalent)
{
    for (std::string_view member : formFactorsWithoutEquivalent)
    {
        EXPECT_EQ(sfpTypeFromDbus(formFactor(member)), port::SFPType::Invalid)
            << member;
    }
}

TEST(SFPTypeFromDbus, UnknownAndUnlistedMembers)
{
    EXPECT_EQ(sfpTypeFromDbus(formFactor("Unknown")), std::nullopt);
    // A member this code does not list, for example one added later.
    EXPECT_EQ(sfpTypeFromDbus(formFactor("Invalid")), std::nullopt);
    EXPECT_EQ(sfpTypeFromDbus(formFactor("SFP112")), std::nullopt);
}

TEST(SFPTypeFromDbus, MalformedValues)
{
    EXPECT_EQ(sfpTypeFromDbus("OSFP"), std::nullopt);
    EXPECT_EQ(sfpTypeFromDbus(""), std::nullopt);
    EXPECT_EQ(sfpTypeFromDbus(formFactorPrefix), std::nullopt);
    EXPECT_EQ(sfpTypeFromDbus(formFactor("qsfp28")), std::nullopt);
    EXPECT_EQ(sfpTypeFromDbus(formFactor("QSFP28 ")), std::nullopt);
}

TEST(MediumTypeFromDbus, MappedMediaClasses)
{
    EXPECT_EQ(mediumTypeFromDbus(mediaType("Optical")),
              port::MediumType::FiberOptic);
    EXPECT_EQ(mediumTypeFromDbus(mediaType("CoPackagedOptics")),
              port::MediumType::FiberOptic);
    EXPECT_EQ(mediumTypeFromDbus(mediaType("OpticalEngine")),
              port::MediumType::FiberOptic);
    EXPECT_EQ(mediumTypeFromDbus(mediaType("ExternalLaserSource")),
              port::MediumType::FiberOptic);
    EXPECT_EQ(mediumTypeFromDbus(mediaType("PassiveCopper")),
              port::MediumType::Copper);
    EXPECT_EQ(mediumTypeFromDbus(mediaType("TwistedPair")),
              port::MediumType::Copper);
}

TEST(MediumTypeFromDbus, MediaClassWithoutAMedium)
{
    // An active cable does not report its medium.
    EXPECT_EQ(mediumTypeFromDbus(mediaType("ActiveCable")),
              port::MediumType::Invalid);
}

TEST(MediumTypeFromDbus, UnknownAndUnlistedMembers)
{
    EXPECT_EQ(mediumTypeFromDbus(mediaType("Unknown")), std::nullopt);
    // A member this code does not list, for example one added later.
    EXPECT_EQ(mediumTypeFromDbus(mediaType("Invalid")), std::nullopt);
    EXPECT_EQ(mediumTypeFromDbus(mediaType("HollowCoreFiber")), std::nullopt);
}

TEST(MediumTypeFromDbus, MalformedValues)
{
    EXPECT_EQ(mediumTypeFromDbus("Optical"), std::nullopt);
    EXPECT_EQ(mediumTypeFromDbus(""), std::nullopt);
    EXPECT_EQ(mediumTypeFromDbus(mediaTypePrefix), std::nullopt);
    EXPECT_EQ(mediumTypeFromDbus(mediaType("optical")), std::nullopt);
    EXPECT_EQ(mediumTypeFromDbus(mediaType("Optical ")), std::nullopt);
    // A member of the other Transceiver enumeration does not match.
    EXPECT_EQ(mediumTypeFromDbus(formFactor("Optical")), std::nullopt);
}

TEST(IdentityValueValid, PrintableValuesWithinTheBound)
{
    EXPECT_TRUE(identityValueValid("VENDOR"));
    EXPECT_TRUE(identityValueValid(""));
    EXPECT_TRUE(identityValueValid("PN-1 rev.A/2"));
    EXPECT_TRUE(identityValueValid(std::string(maxIdentityValueLength, 'A')));
    // Non-ASCII UTF-8 is accepted; the JSON serializer handles it.
    EXPECT_TRUE(identityValueValid("VEND\xc3\x96R"));
}

TEST(IdentityValueValid, ControlCharactersAndOverLongValues)
{
    EXPECT_FALSE(
        identityValueValid(std::string(maxIdentityValueLength + 1, 'A')));
    EXPECT_FALSE(identityValueValid("VEN\x01"
                                    "DOR"));
    EXPECT_FALSE(identityValueValid("VENDOR\x7f"));
    EXPECT_FALSE(identityValueValid("VEN\tDOR"));
    EXPECT_FALSE(identityValueValid("VENDOR\n"));
}

TEST(ParseSFPIdentity, AllInterfacesPublished)
{
    dbus::utility::DBusPropertiesMap properties = {
        {"Present", true},
        {"PrettyName", std::string("Transceiver")},
        {"Available", true},
        {"Manufacturer", std::string("VENDOR")},
        {"PartNumber", std::string("PN-1")},
        {"SerialNumber", std::string("SN-1")},
        {"Version", std::string("A1")},
        {"DateCode", std::string("240115")},
        {"FormFactor", formFactor("QSFP28")},
        {"MediaType", mediaType("Optical")}};
    SFPIdentity identity;
    ASSERT_TRUE(parseSFPIdentity(properties, identity));
    EXPECT_EQ(identity.manufacturer, "VENDOR");
    EXPECT_EQ(identity.partNumber, "PN-1");
    EXPECT_EQ(identity.serialNumber, "SN-1");
    EXPECT_EQ(identity.version, "A1");
    EXPECT_EQ(identity.dateCode, "240115");
    EXPECT_EQ(identity.formFactor, formFactor("QSFP28"));
    EXPECT_EQ(identity.mediaType, mediaType("Optical"));
    EXPECT_EQ(identity.available, true);
}

TEST(ParseSFPIdentity, IdentityInterfacesNotPublished)
{
    // Inventory.Item and Availability only: the producer reports no
    // identity.
    dbus::utility::DBusPropertiesMap properties = {{"Present", true},
                                                   {"Available", false}};
    SFPIdentity identity;
    ASSERT_TRUE(parseSFPIdentity(properties, identity));
    EXPECT_EQ(identity.manufacturer, std::nullopt);
    EXPECT_EQ(identity.partNumber, std::nullopt);
    EXPECT_EQ(identity.serialNumber, std::nullopt);
    EXPECT_EQ(identity.version, std::nullopt);
    EXPECT_EQ(identity.dateCode, std::nullopt);
    EXPECT_EQ(identity.formFactor, std::nullopt);
    EXPECT_EQ(identity.mediaType, std::nullopt);
    EXPECT_EQ(identity.available, false);
}

TEST(ParseSFPIdentity, AssetInterfaceOnly)
{
    dbus::utility::DBusPropertiesMap properties = {
        {"Manufacturer", std::string("VENDOR")},
        {"PartNumber", std::string("PN-1")},
        {"SerialNumber", std::string("")}};
    SFPIdentity identity;
    ASSERT_TRUE(parseSFPIdentity(properties, identity));
    EXPECT_EQ(identity.manufacturer, "VENDOR");
    EXPECT_EQ(identity.partNumber, "PN-1");
    EXPECT_EQ(identity.serialNumber, "");
    EXPECT_EQ(identity.version, std::nullopt);
    EXPECT_EQ(identity.dateCode, std::nullopt);
    EXPECT_EQ(identity.formFactor, std::nullopt);
    EXPECT_EQ(identity.mediaType, std::nullopt);
    EXPECT_EQ(identity.available, std::nullopt);
}

TEST(ParseSFPIdentity, WrongTypeIsAnError)
{
    dbus::utility::DBusPropertiesMap properties = {
        {"Manufacturer", true}, {"PartNumber", std::string("PN-1")}};
    SFPIdentity identity;
    EXPECT_FALSE(parseSFPIdentity(properties, identity));
}

TEST(ParseSFPIdentity, MediaTypeWrongTypeIsAnError)
{
    dbus::utility::DBusPropertiesMap properties = {
        {"FormFactor", formFactor("QSFP28")}, {"MediaType", true}};
    SFPIdentity identity;
    EXPECT_FALSE(parseSFPIdentity(properties, identity));
}

TEST(ParseSFPIdentity, AvailableWrongTypeIsAnError)
{
    dbus::utility::DBusPropertiesMap properties = {
        {"Available", std::string("true")},
        {"PartNumber", std::string("PN-1")}};
    SFPIdentity identity;
    EXPECT_FALSE(parseSFPIdentity(properties, identity));
}

TEST(ParseSFPPresence, Published)
{
    dbus::utility::DBusPropertiesMap properties = {{"Presence", false},
                                                   {"Available", true}};
    SFPPresence presence;
    ASSERT_TRUE(parseSFPPresence(properties, presence));
    EXPECT_EQ(presence.presence, false);
    EXPECT_EQ(presence.available, true);
}

TEST(ParseSFPPresence, NotPublished)
{
    SFPPresence presence;
    ASSERT_TRUE(parseSFPPresence({}, presence));
    EXPECT_EQ(presence.presence, std::nullopt);
    EXPECT_EQ(presence.available, std::nullopt);
}

TEST(ParseSFPPresence, WrongTypeIsAnError)
{
    dbus::utility::DBusPropertiesMap properties = {
        {"Presence", std::string("Present")}, {"Available", true}};
    SFPPresence presence;
    EXPECT_FALSE(parseSFPPresence(properties, presence));
}

TEST(SFPPresenceState, KnownAndAbsent)
{
    EXPECT_FALSE(presenceOf(std::nullopt, std::nullopt).known());
    EXPECT_FALSE(presenceOf(true, std::nullopt).known());
    EXPECT_FALSE(presenceOf(std::nullopt, true).known());
    EXPECT_FALSE(presenceOf(true, false).known());
    // A Not Present reading that is no longer available is unknown, not
    // absent.
    EXPECT_FALSE(presenceOf(false, false).known());
    EXPECT_FALSE(presenceOf(false, false).absent());
    EXPECT_TRUE(presenceOf(true, true).known());
    EXPECT_FALSE(presenceOf(true, true).absent());
    EXPECT_TRUE(presenceOf(false, true).known());
    EXPECT_TRUE(presenceOf(false, true).absent());
}

TEST(RenderPortSFP, PresentModuleWithIdentity)
{
    nlohmann::json sfp = renderPortSFP(fullIdentity(), presenceOf(true, true));
    EXPECT_EQ(sfp["Status"]["State"], "Enabled");
    EXPECT_EQ(sfp["Status"]["Health"], "OK");
    expectIdentityValues(sfp);
    EXPECT_EQ(sfp.size(), size_t{8});
}

TEST(RenderPortSFP, AbsentModuleNullsIdentity)
{
    nlohmann::json sfp = renderPortSFP(fullIdentity(), presenceOf(false, true));
    EXPECT_EQ(sfp["Status"]["State"], "Absent");
    EXPECT_EQ(sfp["Status"]["Health"], "Warning");
    expectIdentityNull(sfp);
}

TEST(RenderPortSFP, PresenceNotAvailableOmitsStatusAndKeepsIdentity)
{
    // The last reading was Not Present but it is no longer available: the
    // presence is unknown, so Status is omitted and the identity is retained.
    nlohmann::json sfp =
        renderPortSFP(fullIdentity(), presenceOf(false, false));
    EXPECT_FALSE(sfp.contains("Status"));
    expectIdentityValues(sfp);
}

TEST(RenderPortSFP, PresentModuleNotAvailableNullsIdentity)
{
    SFPIdentity identity = fullIdentity();
    identity.available = false;
    nlohmann::json sfp = renderPortSFP(identity, presenceOf(true, true));
    EXPECT_EQ(sfp["Status"]["State"], "Enabled");
    EXPECT_EQ(sfp["Status"]["Health"], "OK");
    expectIdentityNull(sfp);
}

TEST(RenderPortSFP, PresentModuleAvailableRendersIdentity)
{
    SFPIdentity identity = fullIdentity();
    identity.available = true;
    nlohmann::json sfp = renderPortSFP(identity, presenceOf(true, true));
    EXPECT_EQ(sfp["Status"]["State"], "Enabled");
    expectIdentityValues(sfp);
}

TEST(RenderPortSFP, PresenceUnknownNotAvailableKeepsIdentity)
{
    SFPIdentity identity = fullIdentity();
    identity.available = false;
    {
        // No presence object.
        nlohmann::json sfp = renderPortSFP(identity, SFPPresence{});
        EXPECT_FALSE(sfp.contains("Status"));
        expectIdentityValues(sfp);
    }
    {
        // A Present reading that is no longer available.
        nlohmann::json sfp = renderPortSFP(identity, presenceOf(true, false));
        EXPECT_FALSE(sfp.contains("Status"));
        expectIdentityValues(sfp);
    }
}

TEST(RenderPortSFP, AbsentModuleNullsIdentityWhateverTheFlag)
{
    SFPIdentity identity = fullIdentity();
    identity.available = true;
    nlohmann::json sfp = renderPortSFP(identity, presenceOf(false, true));
    EXPECT_EQ(sfp["Status"]["State"], "Absent");
    expectIdentityNull(sfp);
}

TEST(RenderPortSFP, PresenceObjectMissingOmitsStatus)
{
    nlohmann::json sfp = renderPortSFP(fullIdentity(), SFPPresence{});
    EXPECT_FALSE(sfp.contains("Status"));
    expectIdentityValues(sfp);
}

TEST(RenderPortSFP, IdentityUnsupportedOmitsMembers)
{
    nlohmann::json sfp = renderPortSFP(SFPIdentity{}, presenceOf(true, true));
    EXPECT_EQ(sfp["Status"]["State"], "Enabled");
    expectNoIdentity(sfp);
    EXPECT_EQ(sfp.size(), size_t{1});
}

TEST(RenderPortSFP, IdentityUnsupportedAbsentModule)
{
    nlohmann::json sfp = renderPortSFP(SFPIdentity{}, presenceOf(false, true));
    EXPECT_EQ(sfp["Status"]["State"], "Absent");
    expectNoIdentity(sfp);
    EXPECT_EQ(sfp.size(), size_t{1});
}

TEST(RenderPortSFP, IdentityUnsupportedAndPresenceUnknownIsEmpty)
{
    nlohmann::json sfp = renderPortSFP(SFPIdentity{}, SFPPresence{});
    EXPECT_TRUE(sfp.is_object());
    EXPECT_TRUE(sfp.empty());
}

TEST(RenderPortSFP, AssetInterfaceOnlyRendersAssetMembers)
{
    SFPIdentity identity;
    identity.manufacturer = "VENDOR";
    identity.partNumber = "PN-1";
    identity.serialNumber = "SN-1";
    nlohmann::json sfp = renderPortSFP(identity, presenceOf(true, true));
    EXPECT_EQ(sfp["Manufacturer"], "VENDOR");
    EXPECT_EQ(sfp["PartNumber"], "PN-1");
    EXPECT_EQ(sfp["SerialNumber"], "SN-1");
    EXPECT_FALSE(sfp.contains("Version"));
    EXPECT_FALSE(sfp.contains("DateCode"));
    EXPECT_FALSE(sfp.contains("Type"));
    EXPECT_FALSE(sfp.contains("MediumType"));
}

TEST(RenderPortSFP, EmptyValuesRenderNull)
{
    SFPIdentity identity = fullIdentity();
    identity.serialNumber = "";
    identity.dateCode = "";
    nlohmann::json sfp = renderPortSFP(identity, presenceOf(true, true));
    ASSERT_TRUE(sfp.contains("SerialNumber"));
    EXPECT_TRUE(sfp["SerialNumber"].is_null());
    ASSERT_TRUE(sfp.contains("DateCode"));
    EXPECT_TRUE(sfp["DateCode"].is_null());
    EXPECT_EQ(sfp["Manufacturer"], "VENDOR");
    EXPECT_EQ(sfp["Version"], "A1");
}

TEST(RenderPortSFP, DateCodeAndVersionAreRenderedVerbatim)
{
    SFPIdentity identity = fullIdentity();
    identity.dateCode = "24011500";
    identity.version = "02";
    nlohmann::json sfp = renderPortSFP(identity, presenceOf(true, true));
    EXPECT_EQ(sfp["DateCode"], "24011500");
    EXPECT_EQ(sfp["Version"], "02");
}

TEST(RenderPortSFP, FormFactorWithoutEquivalentRendersNullType)
{
    SFPIdentity identity = fullIdentity();
    for (std::string_view member : formFactorsWithoutEquivalent)
    {
        identity.formFactor = formFactor(member);
        nlohmann::json sfp = renderPortSFP(identity, presenceOf(true, true));
        ASSERT_TRUE(sfp.contains("Type")) << member;
        EXPECT_TRUE(sfp["Type"].is_null()) << member;
        EXPECT_EQ(sfp["PartNumber"], "PN-1");
    }
}

TEST(RenderPortSFP, UnknownFormFactorOmitsType)
{
    SFPIdentity identity = fullIdentity();
    identity.formFactor = formFactor("Unknown");
    nlohmann::json sfp = renderPortSFP(identity, presenceOf(true, true));
    EXPECT_FALSE(sfp.contains("Type"));
    EXPECT_EQ(sfp["MediumType"], "FiberOptic");
    EXPECT_EQ(sfp["PartNumber"], "PN-1");
}

TEST(RenderPortSFP, UnrecognizedFormFactorOmitsType)
{
    SFPIdentity identity = fullIdentity();
    // A member this code does not list.
    identity.formFactor = formFactor("SFP112");
    nlohmann::json sfp = renderPortSFP(identity, presenceOf(true, true));
    EXPECT_FALSE(sfp.contains("Type"));
    // Not a value of the FormFactor enumeration at all.
    identity.formFactor = "QSFP28";
    sfp = renderPortSFP(identity, presenceOf(true, true));
    EXPECT_FALSE(sfp.contains("Type"));
    EXPECT_EQ(sfp["PartNumber"], "PN-1");
}

TEST(RenderPortSFP, TypeNotPublishedIsOmitted)
{
    SFPIdentity identity = fullIdentity();
    identity.formFactor = std::nullopt;
    nlohmann::json sfp = renderPortSFP(identity, presenceOf(true, true));
    EXPECT_FALSE(sfp.contains("Type"));
    EXPECT_EQ(sfp["DateCode"], "240115");
}

TEST(RenderPortSFP, CopperMediaClassRendersCopper)
{
    SFPIdentity identity = fullIdentity();
    identity.mediaType = mediaType("PassiveCopper");
    nlohmann::json sfp = renderPortSFP(identity, presenceOf(true, true));
    EXPECT_EQ(sfp["MediumType"], "Copper");
    identity.mediaType = mediaType("TwistedPair");
    sfp = renderPortSFP(identity, presenceOf(true, true));
    EXPECT_EQ(sfp["MediumType"], "Copper");
    EXPECT_EQ(sfp["Type"], "QSFP28");
}

TEST(RenderPortSFP, MediaClassWithoutAMediumRendersNullMediumType)
{
    SFPIdentity identity = fullIdentity();
    identity.mediaType = mediaType("ActiveCable");
    nlohmann::json sfp = renderPortSFP(identity, presenceOf(true, true));
    ASSERT_TRUE(sfp.contains("MediumType"));
    EXPECT_TRUE(sfp["MediumType"].is_null());
    EXPECT_EQ(sfp["Type"], "QSFP28");
}

TEST(RenderPortSFP, UnknownOrUnrecognizedMediaClassOmitsMediumType)
{
    SFPIdentity identity = fullIdentity();
    identity.mediaType = mediaType("Unknown");
    nlohmann::json sfp = renderPortSFP(identity, presenceOf(true, true));
    EXPECT_FALSE(sfp.contains("MediumType"));
    EXPECT_EQ(sfp["Type"], "QSFP28");
    // A member this code does not list.
    identity.mediaType = mediaType("HollowCoreFiber");
    sfp = renderPortSFP(identity, presenceOf(true, true));
    EXPECT_FALSE(sfp.contains("MediumType"));
    EXPECT_EQ(sfp["Type"], "QSFP28");
}

TEST(RenderPortSFP, WithheldIdentityNullsTypeAndMediumTypeWhateverTheValue)
{
    SFPIdentity identity = fullIdentity();
    identity.available = false;
    // A value with an equivalent, one without, Unknown and an unlisted one.
    constexpr std::array<std::string_view, 4> members{"OSFP", "QSA", "Unknown",
                                                      "SFP112"};
    constexpr std::array<std::string_view, 4> classes{
        "Optical", "ActiveCable", "Unknown", "HollowCoreFiber"};
    for (size_t i = 0; i < members.size(); ++i)
    {
        identity.formFactor = formFactor(members.at(i));
        identity.mediaType = mediaType(classes.at(i));
        // Absent module.
        nlohmann::json sfp = renderPortSFP(identity, presenceOf(false, true));
        expectIdentityNull(sfp);
        // Present module whose identity is not available.
        sfp = renderPortSFP(identity, presenceOf(true, true));
        expectIdentityNull(sfp);
    }
}

TEST(RenderPortSFP, NotSupportedMarkerOmitsMember)
{
    SFPIdentity identity = fullIdentity();
    identity.partNumber = std::string(propertyNotSupported);
    identity.dateCode = std::string(propertyNotSupported);
    nlohmann::json sfp = renderPortSFP(identity, presenceOf(true, true));
    EXPECT_FALSE(sfp.contains("PartNumber"));
    EXPECT_FALSE(sfp.contains("DateCode"));
    EXPECT_EQ(sfp["SerialNumber"], "SN-1");

    // A withheld identity renders every published member null.
    sfp = renderPortSFP(identity, presenceOf(false, true));
    expectIdentityNull(sfp);
}

TEST(RenderPortSFP, MediaTypeNotPublishedIsOmitted)
{
    SFPIdentity identity = fullIdentity();
    identity.mediaType = std::nullopt;
    nlohmann::json sfp = renderPortSFP(identity, presenceOf(true, true));
    EXPECT_FALSE(sfp.contains("MediumType"));
    EXPECT_EQ(sfp["Type"], "QSFP28");
}

TEST(RenderPortSFP, InvalidIdentityValuesRenderNull)
{
    SFPIdentity identity = fullIdentity();
    identity.manufacturer = "VEN\x01"
                            "DOR";
    identity.partNumber = std::string(maxIdentityValueLength + 1, 'P');
    nlohmann::json sfp = renderPortSFP(identity, presenceOf(true, true));
    ASSERT_TRUE(sfp.contains("Manufacturer"));
    EXPECT_TRUE(sfp["Manufacturer"].is_null());
    ASSERT_TRUE(sfp.contains("PartNumber"));
    EXPECT_TRUE(sfp["PartNumber"].is_null());
    EXPECT_EQ(sfp["SerialNumber"], "SN-1");
}

TEST(SFPCallbacks, PresencePropertiesRenderStatus)
{
    std::shared_ptr<bmcweb::AsyncResp> asyncResp =
        std::make_shared<bmcweb::AsyncResp>();
    std::shared_ptr<SFPContext> ctx = contextWithIdentity();
    dbus::utility::DBusPropertiesMap properties = {{"Presence", true},
                                                   {"Available", true}};

    afterGetPresenceProperties(asyncResp, ctx, {}, properties);

    EXPECT_EQ(asyncResp->res.result(), boost::beast::http::status::ok);
    nlohmann::json& sfp = asyncResp->res.jsonValue["SFP"];
    EXPECT_EQ(sfp["Status"]["State"], "Enabled");
    expectIdentityValues(sfp);
}

TEST(SFPCallbacks, PresencePropertiesAbsentModule)
{
    std::shared_ptr<bmcweb::AsyncResp> asyncResp =
        std::make_shared<bmcweb::AsyncResp>();
    std::shared_ptr<SFPContext> ctx = contextWithIdentity();
    dbus::utility::DBusPropertiesMap properties = {{"Presence", false},
                                                   {"Available", true}};

    afterGetPresenceProperties(asyncResp, ctx, {}, properties);

    nlohmann::json& sfp = asyncResp->res.jsonValue["SFP"];
    EXPECT_EQ(sfp["Status"]["State"], "Absent");
    expectIdentityNull(sfp);
}

TEST(SFPCallbacks, PresencePropertiesErrorOmitsStatus)
{
    std::shared_ptr<bmcweb::AsyncResp> asyncResp =
        std::make_shared<bmcweb::AsyncResp>();
    std::shared_ptr<SFPContext> ctx = contextWithIdentity();

    afterGetPresenceProperties(asyncResp, ctx, errorCode(EBADR), {});

    EXPECT_EQ(asyncResp->res.result(), boost::beast::http::status::ok);
    ASSERT_TRUE(asyncResp->res.jsonValue.contains("SFP"));
    nlohmann::json& sfp = asyncResp->res.jsonValue["SFP"];
    EXPECT_FALSE(sfp.contains("Status"));
    expectIdentityValues(sfp);
}

TEST(SFPCallbacks, EachObjectHasItsOwnAvailableFlag)
{
    dbus::utility::DBusPropertiesMap heldIdentity = {
        {"Available", false}, {"PartNumber", std::string("PN-1")}};
    dbus::utility::DBusPropertiesMap readIdentity = {
        {"Available", true}, {"PartNumber", std::string("PN-1")}};
    {
        // Present module, identity not confirmed for it: null.
        std::shared_ptr<bmcweb::AsyncResp> asyncResp =
            std::make_shared<bmcweb::AsyncResp>();
        std::shared_ptr<SFPContext> ctx = std::make_shared<SFPContext>();
        dbus::utility::DBusPropertiesMap presence = {{"Presence", true},
                                                     {"Available", true}};

        ASSERT_TRUE(readSFPIdentity(asyncResp, ctx, {}, heldIdentity));
        afterGetPresenceProperties(asyncResp, ctx, {}, presence);

        nlohmann::json& sfp = asyncResp->res.jsonValue["SFP"];
        EXPECT_EQ(sfp["Status"]["State"], "Enabled");
        ASSERT_TRUE(sfp.contains("PartNumber"));
        EXPECT_TRUE(sfp["PartNumber"].is_null());
    }
    {
        // Identity read, presence reading not available: the presence is
        // unknown, so there is no Status and the identity is rendered.
        std::shared_ptr<bmcweb::AsyncResp> asyncResp =
            std::make_shared<bmcweb::AsyncResp>();
        std::shared_ptr<SFPContext> ctx = std::make_shared<SFPContext>();
        dbus::utility::DBusPropertiesMap presence = {{"Presence", true},
                                                     {"Available", false}};

        ASSERT_TRUE(readSFPIdentity(asyncResp, ctx, {}, readIdentity));
        afterGetPresenceProperties(asyncResp, ctx, {}, presence);

        nlohmann::json& sfp = asyncResp->res.jsonValue["SFP"];
        EXPECT_FALSE(sfp.contains("Status"));
        EXPECT_EQ(sfp["PartNumber"], "PN-1");
    }
}

TEST(SFPCallbacks, PresenceWrongTypeIsInternalError)
{
    std::shared_ptr<bmcweb::AsyncResp> asyncResp =
        std::make_shared<bmcweb::AsyncResp>();
    std::shared_ptr<SFPContext> ctx = contextWithIdentity();
    dbus::utility::DBusPropertiesMap properties = {
        {"Presence", std::string("Present")}, {"Available", true}};

    afterGetPresenceProperties(asyncResp, ctx, {}, properties);

    EXPECT_EQ(asyncResp->res.result(),
              boost::beast::http::status::internal_server_error);
    EXPECT_EQ(asyncResp->res.jsonValue["error"]["code"],
              "Base.1.19.InternalError");
    EXPECT_FALSE(asyncResp->res.jsonValue.contains("SFP"));
}

TEST(SFPCallbacks, PresenceLookupFailuresKeepIdentity)
{
    std::shared_ptr<SFPContext> ctx = contextWithIdentity();
    {
        std::shared_ptr<bmcweb::AsyncResp> asyncResp =
            std::make_shared<bmcweb::AsyncResp>();
        afterGetPresenceEndpoints(asyncResp, ctx, errorCode(EBADR), {});
        nlohmann::json& sfp = asyncResp->res.jsonValue["SFP"];
        EXPECT_FALSE(sfp.contains("Status"));
        expectIdentityValues(sfp);
    }
    {
        std::shared_ptr<bmcweb::AsyncResp> asyncResp =
            std::make_shared<bmcweb::AsyncResp>();
        afterGetPresenceEndpoints(asyncResp, ctx, {}, {});
        nlohmann::json& sfp = asyncResp->res.jsonValue["SFP"];
        EXPECT_FALSE(sfp.contains("Status"));
        expectIdentityValues(sfp);
    }
    {
        std::shared_ptr<bmcweb::AsyncResp> asyncResp =
            std::make_shared<bmcweb::AsyncResp>();
        afterGetPresenceObject(asyncResp, ctx, "/xyz/presence", errorCode(EIO),
                               {});
        EXPECT_EQ(asyncResp->res.result(), boost::beast::http::status::ok);
        nlohmann::json& sfp = asyncResp->res.jsonValue["SFP"];
        EXPECT_FALSE(sfp.contains("Status"));
        expectIdentityValues(sfp);
    }
}

TEST(SFPCallbacks, NothingReportedOmitsSFP)
{
    std::shared_ptr<bmcweb::AsyncResp> asyncResp =
        std::make_shared<bmcweb::AsyncResp>();
    std::shared_ptr<SFPContext> ctx = std::make_shared<SFPContext>();
    ctx->portPath = portPath;
    ctx->transceiverPath = std::string(portPath) + "/Transceiver";

    afterGetPresenceEndpoints(asyncResp, ctx, errorCode(EBADR), {});

    EXPECT_EQ(asyncResp->res.result(), boost::beast::http::status::ok);
    EXPECT_FALSE(asyncResp->res.jsonValue.contains("SFP"));
}

TEST(SFPCallbacks, OneReportedMemberRendersSFP)
{
    std::shared_ptr<bmcweb::AsyncResp> asyncResp =
        std::make_shared<bmcweb::AsyncResp>();
    std::shared_ptr<SFPContext> ctx = std::make_shared<SFPContext>();
    ctx->portPath = portPath;
    ctx->transceiverPath = std::string(portPath) + "/Transceiver";
    ctx->identity.partNumber = "PN-1";

    afterGetPresenceEndpoints(asyncResp, ctx, errorCode(EBADR), {});

    ASSERT_TRUE(asyncResp->res.jsonValue.contains("SFP"));
    nlohmann::json& sfp = asyncResp->res.jsonValue["SFP"];
    EXPECT_EQ(sfp.size(), size_t{1});
    EXPECT_EQ(sfp["PartNumber"], "PN-1");
}

TEST(SFPCallbacks, IdentityReadFailureKeepsStatus)
{
    std::shared_ptr<bmcweb::AsyncResp> asyncResp =
        std::make_shared<bmcweb::AsyncResp>();
    std::shared_ptr<SFPContext> ctx = std::make_shared<SFPContext>();
    ctx->portPath = portPath;
    ctx->transceiverPath = std::string(portPath) + "/Transceiver";
    dbus::utility::DBusPropertiesMap presence = {{"Presence", true},
                                                 {"Available", true}};

    // A failed read does not end the lookup: the presence object is next.
    EXPECT_TRUE(readSFPIdentity(asyncResp, ctx, errorCode(ETIMEDOUT), {}));
    afterGetPresenceProperties(asyncResp, ctx, {}, presence);

    EXPECT_EQ(asyncResp->res.result(), boost::beast::http::status::ok);
    ASSERT_TRUE(asyncResp->res.jsonValue.contains("SFP"));
    nlohmann::json& sfp = asyncResp->res.jsonValue["SFP"];
    EXPECT_EQ(sfp.size(), size_t{1});
    EXPECT_EQ(sfp["Status"]["State"], "Enabled");
}

TEST(SFPCallbacks, TransceiverPropertiesWrongTypeIsInternalError)
{
    std::shared_ptr<bmcweb::AsyncResp> asyncResp =
        std::make_shared<bmcweb::AsyncResp>();
    std::shared_ptr<SFPContext> ctx = std::make_shared<SFPContext>();
    ctx->portPath = portPath;
    ctx->transceiverPath = std::string(portPath) + "/Transceiver";
    dbus::utility::DBusPropertiesMap properties = {
        {"Manufacturer", true}, {"PartNumber", std::string("PN-1")}};

    afterGetTransceiverProperties(asyncResp, ctx, {}, properties);

    EXPECT_EQ(asyncResp->res.result(),
              boost::beast::http::status::internal_server_error);
    EXPECT_EQ(asyncResp->res.jsonValue["error"]["code"],
              "Base.1.19.InternalError");
    EXPECT_FALSE(asyncResp->res.jsonValue.contains("SFP"));
}

TEST(SFPCallbacks, TransceiverMediaTypeWrongTypeIsInternalError)
{
    std::shared_ptr<bmcweb::AsyncResp> asyncResp =
        std::make_shared<bmcweb::AsyncResp>();
    std::shared_ptr<SFPContext> ctx = std::make_shared<SFPContext>();
    ctx->portPath = portPath;
    ctx->transceiverPath = std::string(portPath) + "/Transceiver";
    dbus::utility::DBusPropertiesMap properties = {
        {"FormFactor", formFactor("QSFP28")}, {"MediaType", true}};

    afterGetTransceiverProperties(asyncResp, ctx, {}, properties);

    EXPECT_EQ(asyncResp->res.result(),
              boost::beast::http::status::internal_server_error);
    EXPECT_EQ(asyncResp->res.jsonValue["error"]["code"],
              "Base.1.19.InternalError");
    EXPECT_FALSE(asyncResp->res.jsonValue.contains("SFP"));
}

TEST(SFPCallbacks, TransceiverObjectLookupIsClassified)
{
    SFPContext ctx;
    ctx.portPath = portPath;
    ctx.transceiverPath = std::string(portPath) + "/Transceiver";
    const dbus::utility::MapperGetObject object = {
        {"xyz.openbmc_project.NSM", {std::string(itemInterface)}}};

    EXPECT_EQ(classifyTransceiverObjectLookup(ctx, {}, object),
              TransceiverObjectLookup::found);
    // Not found, or no service: the port has no transceiver object.
    EXPECT_EQ(classifyTransceiverObjectLookup(ctx, errorCode(EBADR), {}),
              TransceiverObjectLookup::noObject);
    EXPECT_EQ(classifyTransceiverObjectLookup(ctx, {}, {}),
              TransceiverObjectLookup::noObject);
    // Any other D-Bus failure.
    EXPECT_EQ(classifyTransceiverObjectLookup(ctx, errorCode(EIO), {}),
              TransceiverObjectLookup::failed);
    EXPECT_EQ(classifyTransceiverObjectLookup(ctx, errorCode(ETIMEDOUT), {}),
              TransceiverObjectLookup::failed);
}

TEST(SFPCallbacks, TransceiverObjectLookupFailureKeepsStatus)
{
    std::shared_ptr<bmcweb::AsyncResp> asyncResp =
        std::make_shared<bmcweb::AsyncResp>();
    std::shared_ptr<SFPContext> ctx = std::make_shared<SFPContext>();
    ctx->portPath = portPath;
    ctx->transceiverPath = std::string(portPath) + "/Transceiver";
    dbus::utility::DBusPropertiesMap presence = {{"Presence", true},
                                                 {"Available", true}};

    // The lookup goes on to the presence object after this failure.
    ASSERT_EQ(classifyTransceiverObjectLookup(*ctx, errorCode(EIO), {}),
              TransceiverObjectLookup::failed);
    afterGetPresenceProperties(asyncResp, ctx, {}, presence);

    EXPECT_EQ(asyncResp->res.result(), boost::beast::http::status::ok);
    ASSERT_TRUE(asyncResp->res.jsonValue.contains("SFP"));
    nlohmann::json& sfp = asyncResp->res.jsonValue["SFP"];
    EXPECT_EQ(sfp.size(), size_t{1});
    EXPECT_EQ(sfp["Status"]["State"], "Enabled");
}

// Disabled: populatePortSFP() only issues the first mapper call, and a unit
// test has no system bus to send it on.
TEST(SFPCallbacks, DISABLED_PopulatePortSFPOnSystemBus)
{
    boost::asio::io_context ioc;
    sdbusplus::asio::connection conn(ioc);
    crow::connections::systemBus = &conn;
    std::shared_ptr<bmcweb::AsyncResp> asyncResp =
        std::make_shared<bmcweb::AsyncResp>();

    populatePortSFP(asyncResp, portPath);
    ioc.run_for(std::chrono::milliseconds(100));
    crow::connections::systemBus = nullptr;

    // No transceiver object behind this port: the Port has no SFP member.
    EXPECT_EQ(asyncResp->res.result(), boost::beast::http::status::ok);
    EXPECT_FALSE(asyncResp->res.jsonValue.contains("SFP"));
}

TEST(SFPCallbacks, TransceiverLookupFailuresOmitSFP)
{
    std::shared_ptr<SFPContext> ctx = std::make_shared<SFPContext>();
    ctx->portPath = portPath;
    ctx->transceiverPath = std::string(portPath) + "/Transceiver";
    {
        std::shared_ptr<bmcweb::AsyncResp> asyncResp =
            std::make_shared<bmcweb::AsyncResp>();
        afterGetTransceiverObject(asyncResp, ctx, errorCode(EBADR), {});
        EXPECT_FALSE(asyncResp->res.jsonValue.contains("SFP"));
        afterGetTransceiverObject(asyncResp, ctx, {}, {});
        EXPECT_EQ(asyncResp->res.result(), boost::beast::http::status::ok);
        EXPECT_FALSE(asyncResp->res.jsonValue.contains("SFP"));
    }
    {
        std::shared_ptr<bmcweb::AsyncResp> asyncResp =
            std::make_shared<bmcweb::AsyncResp>();
        afterGetTransceiverEndpoints(asyncResp, portPath, errorCode(EBADR), {});
        EXPECT_FALSE(asyncResp->res.jsonValue.contains("SFP"));
        afterGetTransceiverEndpoints(asyncResp, portPath, {}, {});
        EXPECT_EQ(asyncResp->res.result(), boost::beast::http::status::ok);
        EXPECT_FALSE(asyncResp->res.jsonValue.contains("SFP"));
    }
}

} // namespace
} // namespace redfish::port_sfp_utils
