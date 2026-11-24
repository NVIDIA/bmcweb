// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES.
// All rights reserved.
#include "registries.hpp"
#include "registries/oem/nvidia_update_message_registry.hpp"

#include <nlohmann/json.hpp>

#include <array>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>

#include <gtest/gtest.h>

namespace redfish::registries
{
namespace
{

using Reg = NvidiaUpdate;

TEST(NvidiaUpdateRegistry, HeaderIdentity)
{
    EXPECT_STREQ(Reg::header.registryPrefix, "NvidiaUpdate");
    EXPECT_EQ(Reg::header.versionMajor, 1U);
    EXPECT_EQ(Reg::header.versionMinor, 4U);
    EXPECT_EQ(Reg::header.versionPatch, 0U);
}

TEST(NvidiaUpdateRegistry, EntriesAlphabetical)
{
    // parse_registries.py emits entries sorted by message key; the Index enum
    // is positional, so ordering is load-bearing.
    ASSERT_EQ(Reg::registry.size(), 79U);
    for (size_t i = 1; i < Reg::registry.size(); i++)
    {
        EXPECT_LT(std::string_view(Reg::registry[i - 1].first),
                  std::string_view(Reg::registry[i].first))
            << "registry not sorted at index " << i;
    }
}

TEST(NvidiaUpdateRegistry, CommandReportingEntriesRenderWithoutPlaceholders)
{
    const std::array<std::pair<std::string_view, Reg::Index>, 19> entries{{
        {"ComponentImageNotSupported", Reg::Index::componentImageNotSupported},
        {"ComponentImageSetIncomplete",
         Reg::Index::componentImageSetIncomplete},
        {"ComponentUpdateRejected", Reg::Index::componentUpdateRejected},
        {"FirmwareDeviceAlreadyInUpdateMode",
         Reg::Index::firmwareDeviceAlreadyInUpdateMode},
        {"FirmwareDeviceUnableToEnterUpdateMode",
         Reg::Index::firmwareDeviceUnableToEnterUpdateMode},
        {"FirmwareDeviceUpdateIncomplete",
         Reg::Index::firmwareDeviceUpdateIncomplete},
        {"FirmwarePackageDuplicateDeviceMatch",
         Reg::Index::firmwarePackageDuplicateDeviceMatch},
        {"FirmwareUpdateRetryRequested",
         Reg::Index::firmwareUpdateRetryRequested},
        {"PLDMCommandDecodingFailed", Reg::Index::pLDMCommandDecodingFailed},
        {"PLDMCommandEncodingFailed", Reg::Index::pLDMCommandEncodingFailed},
        {"PLDMCommandFailed", Reg::Index::pLDMCommandFailed},
        {"PLDMCommandInputInvalid", Reg::Index::pLDMCommandInputInvalid},
        {"PLDMCommandResponseTimedOut",
         Reg::Index::pLDMCommandResponseTimedOut},
        {"PLDMComponentResponseFailed",
         Reg::Index::pLDMComponentResponseFailed},
        {"PLDMDeviceNotReady", Reg::Index::pLDMDeviceNotReady},
        {"SelfContainedActivationFailed",
         Reg::Index::selfContainedActivationFailed},
        {"SelfContainedActivationNotPermitted",
         Reg::Index::selfContainedActivationNotPermitted},
        {"SelfContainedActivationStatusCheckFailed",
         Reg::Index::selfContainedActivationStatusCheckFailed},
        {"SelfContainedActivationTimedOut",
         Reg::Index::selfContainedActivationTimedOut},
    }};
    for (const auto& [key, registryIndex] : entries)
    {
        SCOPED_TRACE(key);
        const auto index = static_cast<size_t>(registryIndex);
        ASSERT_LT(index, Reg::registry.size());
        ASSERT_EQ(std::string_view(Reg::registry[index].first), key);
        const auto& definition = Reg::registry[index].second;
        const std::array<std::string_view, 4> args{
            "command-or-device", "component-or-command", "code", "packet"};
        ASSERT_LE(definition.numberOfArgs, args.size());
        nlohmann::json::object_t message =
            getLogFromRegistry(Reg::header, Reg::registry, index,
                               std::span(args).first(definition.numberOfArgs));
        EXPECT_EQ(message.at("MessageId"),
                  "NvidiaUpdate.1.4." + std::string(key));
        EXPECT_EQ(message.at("MessageArgs").size(), definition.numberOfArgs);
        EXPECT_EQ(message.at("Message").get<std::string>().find('%'),
                  std::string::npos);
        EXPECT_FALSE(message.at("Resolution").get<std::string>().empty());
    }
}

TEST(NvidiaUpdateRegistry, ComponentTableResponsesAreInformational)
{
    for (const auto* const key :
         {"ComponentImageNotSupported", "ComponentImageSetIncomplete",
          "PLDMComponentResponseFailed", "FirmwarePackageDuplicateDeviceMatch"})
    {
        for (const auto& entry : Reg::registry)
        {
            if (std::string_view(entry.first) == key)
            {
                EXPECT_STREQ(entry.second.messageSeverity, "OK");
            }
        }
    }
}

TEST(NvidiaUpdateRegistry, RetryRequestedDoesNotClaimAutomaticRetries)
{
    for (const auto& entry : Reg::registry)
    {
        if (std::string_view(entry.first) == "FirmwareUpdateRetryRequested")
        {
            EXPECT_EQ(entry.second.numberOfArgs, 2U);
            EXPECT_NE(std::string_view(entry.second.message)
                          .find("did not automatically retry"),
                      std::string_view::npos);
        }
    }
}

TEST(NvidiaUpdateRegistry, PreUpdateValidationIndexMatchesArray)
{
    const std::array<std::pair<Reg::Index, std::string_view>, 2> expected = {{
        {Reg::Index::preUpdateValidationFailed, "PreUpdateValidationFailed"},
        {Reg::Index::firmwarePackageComponentImageMissing,
         "FirmwarePackageComponentImageMissing"},
    }};
    for (const auto& [index, key] : expected)
    {
        EXPECT_EQ(
            std::string_view(Reg::registry[static_cast<size_t>(index)].first),
            key);
    }
}

TEST(NvidiaUpdateRegistry, PreUpdateValidationArgCountsAndSeverity)
{
    const auto& summary =
        Reg::registry[static_cast<size_t>(
                          Reg::Index::preUpdateValidationFailed)]
            .second;
    EXPECT_STREQ(summary.messageSeverity, "Critical");
    EXPECT_EQ(summary.numberOfArgs, 0U);

    const auto& coverage =
        Reg::registry[static_cast<size_t>(
                          Reg::Index::firmwarePackageComponentImageMissing)]
            .second;
    EXPECT_STREQ(coverage.messageSeverity, "Critical");
    EXPECT_EQ(coverage.numberOfArgs, 1U);
}

TEST(NvidiaUpdateRegistry, ComponentIdentityContractsRemainDistinct)
{
    const auto& legacy =
        Reg::registry[static_cast<size_t>(Reg::Index::componentUpdateSkipped)]
            .second;
    EXPECT_EQ(legacy.numberOfArgs, 2U);
    EXPECT_STREQ(legacy.message,
                 "The update operation for the component %1 is skipped "
                 "because %2.");

    const auto& identical =
        Reg::registry[static_cast<size_t>(Reg::Index::componentImageIdentical)]
            .second;
    EXPECT_EQ(identical.numberOfArgs, 3U);
    EXPECT_STREQ(
        identical.message,
        "Component '%1' in the package with version '%2' has comparison "
        "stamp '%3', matching the comparison stamp of the installed "
        "version, so the update was skipped.");
}

TEST(NvidiaUpdateRegistry, RenderedMessageIdIsTwoPart)
{
    // getLogFromRegistry renders "<prefix>.<major>.<minor>.<Key>" - the exact
    // string the FW-update Task Messages[] carries and the IT plan asserts.
    const std::string name = "HGX_FW_GPU_0";
    nlohmann::json::object_t log = getLogFromRegistry(
        Reg::header, Reg::registry,
        static_cast<size_t>(Reg::Index::firmwarePackageComponentImageMissing),
        std::to_array<std::string_view>({name}));
    EXPECT_EQ(log["MessageId"],
              "NvidiaUpdate.1.4.FirmwarePackageComponentImageMissing");
    EXPECT_EQ(log["MessageSeverity"], "Critical");
    const std::string* message = log["Message"].get_ptr<const std::string*>();
    ASSERT_NE(message, nullptr);
    EXPECT_NE(message->find(name), std::string::npos);
    ASSERT_TRUE(log["MessageArgs"].is_array());
    EXPECT_EQ(log["MessageArgs"][0], name);
}

TEST(NvidiaUpdateRegistry, SummaryRendersWithNoArgs)
{
    nlohmann::json::object_t log = getLogFromRegistry(
        Reg::header, Reg::registry,
        static_cast<size_t>(Reg::Index::preUpdateValidationFailed), {});
    EXPECT_EQ(log["MessageId"], "NvidiaUpdate.1.4.PreUpdateValidationFailed");
    EXPECT_EQ(
        log["Message"],
        "The firmware update request was rejected because one or more target components failed pre-update validation.");
}

} // namespace
} // namespace redfish::registries
