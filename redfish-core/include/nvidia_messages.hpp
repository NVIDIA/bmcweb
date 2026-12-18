/*
 * SPDX-FileCopyrightText: Copyright (c) 2021-2024 NVIDIA CORPORATION &
 * AFFILIATES. All rights reserved. SPDX-License-Identifier: Apache-2.0
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 * http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */
#pragma once

#include "error_message_utils.hpp"
#include "error_messages.hpp"
#include "registries/oem/nvidia_account_message_registry.hpp"
#include "registries/oem/nvidia_factory_reset_message_registry.hpp"
#include "registries/oem/nvidia_resource_event_message_registry.hpp"
#include "registries/oem/nvidia_update_message_registry.hpp"
#include "registries/openbmc_message_registry.hpp"

#include <nlohmann/json.hpp>

#include <array>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace redfish::messages
{

/**
 * @brief Method to get error message from NVIDIA message registry
 *
 * @param[in] name - registry index
 * @param[in] args - argument
 * @return nlohmann::json
 */
inline nlohmann::json getLogNvidia(
    redfish::registries::NvidiaUpdate::Index name,
    std::span<const std::string_view> args)
{
    size_t index = static_cast<size_t>(name);
    if (index >= redfish::registries::NvidiaUpdate::registry.size())
    {
        return {};
    }
    return getLogFromRegistry(redfish::registries::NvidiaUpdate::header,
                              redfish::registries::NvidiaUpdate::registry,
                              index, args);
}

/**
 * @brief Method to get error message from the NVIDIA update registry by
 * MessageId
 */
inline nlohmann::json getLogNvidia(std::string_view messageId,
                                   std::span<const std::string> args)
{
    std::optional<redfish::registries::MessageId> components =
        redfish::registries::getMessageComponents(messageId);
    if (!components ||
        components->registryName !=
            redfish::registries::NvidiaUpdate::header.registryPrefix)
    {
        return {};
    }

    size_t index = 0;
    for (const auto& entry : redfish::registries::NvidiaUpdate::registry)
    {
        if (components->messageKey == entry.first)
        {
            std::vector<std::string_view> argViews;
            argViews.reserve(args.size());
            for (const std::string& arg : args)
            {
                argViews.emplace_back(arg);
            }
            return getLogFromRegistry(
                redfish::registries::NvidiaUpdate::header,
                redfish::registries::NvidiaUpdate::registry, index, argViews);
        }
        ++index;
    }
    return {};
}

/**
 * @brief Method to get error message from the NVIDIA update registry by
 * MessageId
 */
inline nlohmann::json getLogNvidia(
    redfish::registries::NvidiaResourceEvent::Index name,
    std::span<const std::string_view> args)
{
    size_t index = static_cast<size_t>(name);
    if (index >= redfish::registries::NvidiaResourceEvent::registry.size())
    {
        return {};
    }
    return getLogFromRegistry(
        redfish::registries::NvidiaResourceEvent::header,
        redfish::registries::NvidiaResourceEvent::registry, index, args);
}

/**
 * @brief Method to get error message from NVIDIA account registry
 */
inline nlohmann::json getLogNvidia(
    redfish::registries::NvidiaAccount::Index name,
    std::span<const std::string_view> args)
{
    size_t index = static_cast<size_t>(name);
    if (index >= redfish::registries::NvidiaAccount::registry.size())
    {
        return {};
    }
    return getLogFromRegistry(redfish::registries::NvidiaAccount::header,
                              redfish::registries::NvidiaAccount::registry,
                              index, args);
}

inline nlohmann::json accountTypeRestricted(std::string_view arg1)
{
    std::array<std::string_view, 1> args{arg1};
    return getLogNvidia(
        redfish::registries::NvidiaAccount::Index::accountTypeRestricted, args);
}

inline void accountTypeRestricted(crow::Response& res, std::string_view arg1)
{
    res.result(boost::beast::http::status::bad_request);
    addMessageToErrorJson(res.jsonValue, accountTypeRestricted(arg1));
}

inline nlohmann::json preUpdateValidationFailed()
{
    std::array<std::string_view, 0> args{};
    return getLogNvidia(
        redfish::registries::NvidiaUpdate::Index::preUpdateValidationFailed,
        args);
}

inline nlohmann::json firmwarePackageComponentImageMissing(
    std::string_view arg1)
{
    std::array<std::string_view, 1> args{arg1};
    return getLogNvidia(redfish::registries::NvidiaUpdate::Index::
                            firmwarePackageComponentImageMissing,
                        args);
}

inline nlohmann::json debugTokenAlreadyInstalled(std::string_view arg1)
{
    std::array<std::string_view, 1> args{arg1};
    return getLogNvidia(
        redfish::registries::NvidiaUpdate::Index::debugTokenAlreadyInstalled,
        args);
}

inline void debugTokenAlreadyInstalled(crow::Response& res,
                                       std::string_view arg1)
{
    res.result(boost::beast::http::status::service_unavailable);
    addMessageToErrorJson(res.jsonValue, debugTokenAlreadyInstalled(arg1));
}

inline nlohmann::json debugTokenInstallationSuccess(std::string_view arg1)
{
    std::array<std::string_view, 1> args{arg1};
    return getLogNvidia(
        redfish::registries::NvidiaUpdate::Index::debugTokenInstallationSuccess,
        args);
}

inline nlohmann::json debugTokenRequestSuccess(std::string_view arg1)
{
    std::array<std::string_view, 1> args{arg1};
    return getLogNvidia(
        redfish::registries::NvidiaUpdate::Index::debugTokenRequestSuccess,
        args);
}

inline nlohmann::json debugTokenStatusSuccess(std::string_view arg1)
{
    std::array<std::string_view, 1> args{arg1};
    return getLogNvidia(
        redfish::registries::NvidiaUpdate::Index::debugTokenStatusSuccess,
        args);
}

inline nlohmann::json debugTokenUnsupported(std::string_view arg1)
{
    std::array<std::string_view, 1> args{arg1};
    return getLogNvidia(
        redfish::registries::NvidiaUpdate::Index::debugTokenUnsupported, args);
}

inline void debugTokenUnsupported(crow::Response& res, std::string_view arg1)
{
    res.result(boost::beast::http::status::not_implemented);
    addMessageToErrorJson(res.jsonValue, debugTokenUnsupported(arg1));
}

inline nlohmann::json debugTokenEraseFailed(std::string_view arg1,
                                            std::string_view arg2)
{
    std::array<std::string_view, 2> args{arg1, arg2};
    return getLogNvidia(
        redfish::registries::NvidiaUpdate::Index::debugTokenEraseFailed, args);
}

inline nlohmann::json debugTokenEraseSuccess(std::string_view arg1)
{
    std::array<std::string_view, 1> args{arg1};
    return getLogNvidia(
        redfish::registries::NvidiaUpdate::Index::debugTokenEraseSuccess, args);
}

inline nlohmann::json debugTokenEraseSkipped(std::string_view arg1)
{
    std::array<std::string_view, 1> args{arg1};
    return getLogNvidia(
        redfish::registries::NvidiaUpdate::Index::debugTokenEraseSkipped, args);
}

inline nlohmann::json debugTokenNotInstalled(std::string_view arg1)
{
    std::array<std::string_view, 1> args{arg1};
    return getLogNvidia(
        redfish::registries::NvidiaUpdate::Index::debugTokenNotInstalled, args);
}

inline nlohmann::json debugTokenInstallationFailed(std::string_view arg1,
                                                   std::string_view arg2)
{
    std::array<std::string_view, 2> args{arg1, arg2};
    return getLogNvidia(
        redfish::registries::NvidiaUpdate::Index::debugTokenInstallationFailed,
        args);
}

inline nlohmann::json debugTokenInstallationSkipped(std::string_view arg1)
{
    std::array<std::string_view, 1> args{arg1};
    return getLogNvidia(
        redfish::registries::NvidiaUpdate::Index::debugTokenInstallationSkipped,
        args);
}

inline nlohmann::json dotActionResponseError(std::string_view arg1)
{
    std::array<std::string_view, 1> args{arg1};
    return getLogNvidia(
        redfish::registries::NvidiaUpdate::Index::dOTActionResponseError, args);
}

inline void dotActionResponseError(crow::Response& res, std::string_view arg1)
{
    res.result(boost::beast::http::status::internal_server_error);
    addMessageToErrorJson(res.jsonValue, dotActionResponseError(arg1));
}

inline nlohmann::json dotMctpStatusError(std::string_view arg1)
{
    std::array<std::string_view, 1> args{arg1};
    return getLogNvidia(
        redfish::registries::NvidiaUpdate::Index::dOTMCTPStatusError, args);
}

inline void dotMctpStatusError(crow::Response& res, std::string_view arg1)
{
    res.result(boost::beast::http::status::internal_server_error);
    addMessageToErrorJson(res.jsonValue, dotMctpStatusError(arg1));
}

inline nlohmann::json componentUpdateSkipped(std::string_view arg1,
                                             std::string_view arg2)
{
    std::array<std::string_view, 2> args{arg1, arg2};
    return getLogNvidia(
        redfish::registries::NvidiaUpdate::Index::componentUpdateSkipped, args);
}

inline nlohmann::json componentUpdateTime(std::string_view arg1,
                                          std::string_view arg2)
{
    std::array<std::string_view, 2> args{arg1, arg2};
    return getLogNvidia(
        redfish::registries::NvidiaUpdate::Index::componentUpdateTime, args);
}

inline nlohmann::json recoveryStarted(std::string_view arg1)
{
    std::array<std::string_view, 1> args{arg1};
    return getLogNvidia(
        redfish::registries::NvidiaUpdate::Index::recoveryStarted, args);
}

inline nlohmann::json recoverySuccessful(std::string_view arg1)
{
    std::array<std::string_view, 1> args{arg1};
    return getLogNvidia(
        redfish::registries::NvidiaUpdate::Index::recoverySuccessful, args);
}

inline nlohmann::json firmwareInRecovery(std::string_view arg1)
{
    std::array<std::string_view, 1> args{arg1};
    return getLogNvidia(
        redfish::registries::NvidiaUpdate::Index::firmwareInRecovery, args);
}

inline nlohmann::json firmwareNotInRecovery(std::string_view arg1)
{
    std::array<std::string_view, 1> args{arg1};
    return getLogNvidia(
        redfish::registries::NvidiaUpdate::Index::firmwareNotInRecovery, args);
}

inline nlohmann::json enterDOTRecovery(std::string_view arg1)
{
    std::array<std::string_view, 1> args{arg1};
    return getLogNvidia(
        redfish::registries::NvidiaUpdate::Index::enterDOTRecovery, args);
}

inline nlohmann::json forceRecoveryPowerOffRequired(std::string_view arg1)
{
    std::array<std::string_view, 1> args{arg1};
    return getLogNvidia(
        redfish::registries::NvidiaUpdate::Index::forceRecoveryPowerOffRequired,
        args);
}

inline void forceRecoveryPowerOffRequired(crow::Response& res,
                                          std::string_view arg1)
{
    res.result(boost::beast::http::status::conflict);
    addMessageToErrorJson(res.jsonValue, forceRecoveryPowerOffRequired(arg1));
}

inline nlohmann::json forceRecoveryPowerOnRequired(std::string_view arg1)
{
    std::array<std::string_view, 1> args{arg1};
    return getLogNvidia(
        redfish::registries::NvidiaUpdate::Index::forceRecoveryPowerOnRequired,
        args);
}

inline void forceRecoveryPowerOnRequired(crow::Response& res,
                                         std::string_view arg1)
{
    addMessageToJsonRoot(res.jsonValue, forceRecoveryPowerOnRequired(arg1));
}

inline nlohmann::json bmcDriverErrorsDetected(
    std::string_view arg1, std::string_view arg2, std::string_view arg3)
{
    std::array<std::string_view, 3> args{arg1, arg2, arg3};
    return getLogNvidia(redfish::registries::NvidiaResourceEvent::Index::
                            bmcDriverErrorsDetected,
                        args);
}

inline nlohmann::json deviceDriverErrorsDetected(
    std::string_view arg1, std::string_view arg2, std::string_view arg3)
{
    std::array<std::string_view, 3> args{arg1, arg2, arg3};
    return getLogNvidia(redfish::registries::NvidiaResourceEvent::Index::
                            deviceDriverErrorsDetected,
                        args);
}

inline nlohmann::json mctpDiscoveryCommandFailed(
    std::string_view arg1, std::string_view arg2, std::string_view arg3)
{
    std::array<std::string_view, 3> args{arg1, arg2, arg3};
    return getLogNvidia(redfish::registries::NvidiaResourceEvent::Index::
                            mCTPDiscoveryCommandFailed,
                        args);
}

inline nlohmann::json headerValueInvalid(
    std::string_view arg1, std::string_view arg2, std::string_view arg3)
{
    std::array<std::string_view, 3> args{arg1, arg2, arg3};
    return getLogNvidia(
        redfish::registries::NvidiaUpdate::Index::headerValueInvalid, args);
}

inline nlohmann::json malformedMultipartRequest(std::string_view arg1)
{
    std::array<std::string_view, 1> args{arg1};
    return getLogNvidia(
        redfish::registries::NvidiaUpdate::Index::malformedMultipartRequest,
        args);
}

inline nlohmann::json firmwarePackageSizeExceeded(
    std::string_view arg1, std::string_view arg2, std::string_view arg3)
{
    std::array<std::string_view, 3> args{arg1, arg2, arg3};
    return getLogNvidia(
        redfish::registries::NvidiaUpdate::Index::firmwarePackageSizeExceeded,
        args);
}

inline nlohmann::json firmwarePackageStagingError(std::string_view arg1,
                                                  std::string_view arg2)
{
    std::array<std::string_view, 2> args{arg1, arg2};
    return getLogNvidia(
        redfish::registries::NvidiaUpdate::Index::firmwarePackageStagingError,
        args);
}

inline nlohmann::json firmwareUpdateInProgress(std::string_view arg1)
{
    std::array<std::string_view, 1> args{arg1};
    return getLogNvidia(
        redfish::registries::NvidiaUpdate::Index::firmwareUpdateInProgress,
        args);
}

inline nlohmann::json firmwareUpdateTargetInvalid(std::string_view arg1)
{
    std::array<std::string_view, 1> args{arg1};
    return getLogNvidia(
        redfish::registries::NvidiaUpdate::Index::firmwareUpdateTargetInvalid,
        args);
}

inline nlohmann::json firmwarePackageEmpty(std::string_view arg1)
{
    std::array<std::string_view, 1> args{arg1};
    return getLogNvidia(
        redfish::registries::NvidiaUpdate::Index::firmwarePackageEmpty, args);
}

inline nlohmann::json firmwareUpdateInitiationError(std::string_view arg1)
{
    std::array<std::string_view, 1> args{arg1};
    return getLogNvidia(
        redfish::registries::NvidiaUpdate::Index::firmwareUpdateInitiationError,
        args);
}

inline nlohmann::json firmwarePackage(std::string_view arg1)
{
    std::array<std::string_view, 1> args{arg1};
    return getLogNvidia(
        redfish::registries::NvidiaUpdate::Index::firmwarePackage, args);
}

inline nlohmann::json activateSuccessful(std::string_view arg1,
                                         std::string_view arg2)
{
    std::array<std::string_view, 2> args{arg1, arg2};
    return getLogNvidia(
        redfish::registries::NvidiaUpdate::Index::activateSuccessful, args);
}

inline nlohmann::json imageCopyCompleted(std::string_view arg1)
{
    std::array<std::string_view, 1> args{arg1};
    return getLogNvidia(
        redfish::registries::NvidiaUpdate::Index::imageCopyCompleted, args);
}

inline nlohmann::json serviceRestart(std::string_view arg1)
{
    std::array<std::string_view, 1> args{arg1};
    size_t index = static_cast<size_t>(
        redfish::registries::Openbmc::Index::serviceRestart);
    if (index >= redfish::registries::Openbmc::registry.size())
    {
        return {};
    }
    return getLogFromRegistry(redfish::registries::Openbmc::header,
                              redfish::registries::Openbmc::registry, index,
                              args);
}

// A flow that holds FactoryResetManager's shared Progress object.
// The message is NvidiaFactoryReset.ProcessInProgress.
inline nlohmann::json processInProgress()
{
    constexpr std::array<std::string_view, 0> args{};
    return getLogFromRegistry(
        redfish::registries::NvidiaFactoryReset::header,
        redfish::registries::NvidiaFactoryReset::registry,
        static_cast<size_t>(
            redfish::registries::NvidiaFactoryReset::Index::processInProgress),
        args);
}

inline void processInProgress(crow::Response& res)
{
    res.result(boost::beast::http::status::conflict);
    addMessageToErrorJson(res.jsonValue, processInProgress());
}

} // namespace redfish::messages
