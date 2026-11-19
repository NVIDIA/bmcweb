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

#include "debug_token/request_utils.hpp"
#include "debug_token/unified/action.hpp"
#include "debug_token/unified/request.hpp"
#include "debug_token/unified/utils.hpp"
#include "multipart_parser.hpp"
#include "nvidia_messages.hpp"
#include "nvidia_trusted_component_oem.hpp"
#include "query.hpp"
#include "registries/privilege_registry.hpp"
#include "trusted_components.hpp"
#include "update_service.hpp"
#include "utils/chassis_utils.hpp"
#include "utils/hex_utils.hpp"
#include "utils/json_utils.hpp"
#include "utils/memfd_utils.hpp"
#include "utils/nvidia_device_prefix.hpp"

#include <cstdint>
#include <format>
#include <functional>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <variant>

namespace redfish
{

namespace debug_token
{

// Cache for storing generated token data
// Key: "chassisId:componentId", Value: binary token data
inline std::unordered_map<std::string, std::vector<uint8_t>>&
    getTokenDataCache()
{
    static std::unordered_map<std::string, std::vector<uint8_t>> tokenDataCache;
    return tokenDataCache;
}

static void eraseInstallCallback(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisId, const std::string& componentId,
    const unified::action::Result& result)
{
    if (std::holds_alternative<NsmResult>(result))
    {
        const auto& [code, message] = std::get<NsmResult>(result);
        if (code == debugTokenUnsupportedNsmErrorCode)
        {
            // No debug token support means no DebugTokens resource.
            messages::resourceNotFound(asyncResp->res, "DebugTokens",
                                       componentId);
        }
        else if (code == debugTokenSuccessNsmErrorCode)
        {
            messages::success(asyncResp->res);
        }
        else
        {
            messages::resourceErrorsDetectedFormatError(
                asyncResp->res,
                std::format("{} TrustedComponents {}", chassisId, componentId),
                message);
        }
    }
    else
    {
        messages::internalError(asyncResp->res);
    }
}

static void generateTokenRequestCallback(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisId, const std::string& componentId,
    const unified::spdm_request::Result& result)
{
    if (std::holds_alternative<std::vector<uint8_t>>(result))
    {
        // TLV structure already contains its own header, no need for additional
        // header
        auto tokenFile =
            generateTokenRequestFile({std::get<std::vector<uint8_t>>(result)});
        std::string cacheKey = std::format("{}:{}", chassisId, componentId);
        getTokenDataCache()[cacheKey] = std::move(tokenFile);
        asyncResp->res.jsonValue["BinaryTokenURI"] =
            std::format("/redfish/v1/Chassis/{}/TrustedComponents/{}/token",
                        chassisId, componentId);
    }
    else if (std::holds_alternative<std::string>(result))
    {
        std::string cacheKey = std::format("{}:{}", chassisId, componentId);
        getTokenDataCache().erase(cacheKey);
        std::string error = std::get<std::string>(result);
        if (error == "Error_RequesterCommunication")
        {
            // No debug token support means no DebugTokens resource.
            messages::resourceNotFound(asyncResp->res, "DebugTokens",
                                       componentId);
        }
        else if (error == unified::spdm_request::spdmResponderBusyRetry)
        {
            // Another SPDM operation was using this responder.
            messages::serviceTemporarilyUnavailable(asyncResp->res, "5");
        }
        else
        {
            messages::resourceErrorsDetectedFormatError(
                asyncResp->res,
                std::format("{} TrustedComponents {} ", chassisId, componentId),
                "SPDM error: " + error);
        }
    }
    else
    {
        std::string cacheKey = std::format("{}:{}", chassisId, componentId);
        getTokenDataCache().erase(cacheKey);
        messages::internalError(asyncResp->res);
    }
}

static void tokenStatusCallback(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisId, const std::string& componentId,
    const uint32_t& tokenId, const unified::action::Result& result)
{
    if (std::holds_alternative<NsmResult>(result))
    {
        const auto& [code, message] = std::get<NsmResult>(result);
        if (code == debugTokenUnsupportedNsmErrorCode)
        {
            // No debug token support means no DebugTokens resource.
            messages::resourceNotFound(asyncResp->res, "DebugTokens",
                                       componentId);
        }
        else
        {
            messages::resourceErrorsDetectedFormatError(
                asyncResp->res,
                std::format("{} TrustedComponents {}", chassisId, componentId),
                message);
        }
    }
    else if (std::holds_alternative<unified::TokenStatus>(result))
    {
        auto tokenStatus = std::get<unified::TokenStatus>(result);
        if (tokenId >= tokenStatus.tokenTypesSubtypes.size())
        {
            messages::resourceNotFound(
                asyncResp->res,
                std::format("{} TrustedComponents {} Oem Nvidia DebugTokens",
                            chassisId, componentId),
                std::to_string(tokenId));
            return;
        }
        auto& resJson = asyncResp->res.jsonValue;
        unified::tokenStatusToJson(tokenStatus, tokenId, resJson);
        resJson["@odata.id"] = std::format(
            "/redfish/v1/Chassis/{}/TrustedComponents/{}/Oem/Nvidia/DebugTokens/{}",
            chassisId, componentId, tokenId);
        resJson["@odata.type"] = "#NvidiaDebugToken.v1_2_0.NvidiaDebugToken";
        resJson["Id"] = std::to_string(tokenId);
        resJson["Name"] =
            std::format("{} TrustedComponents {} Oem Nvidia DebugTokens {}",
                        chassisId, componentId, tokenId);
    }
    else
    {
        messages::internalError(asyncResp->res);
    }
}

static void tokenCollectionCallback(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisId, const std::string& componentId,
    const unified::action::Result& result)
{
    if (std::holds_alternative<NsmResult>(result))
    {
        const auto& [code, message] = std::get<NsmResult>(result);
        if (code == debugTokenUnsupportedNsmErrorCode)
        {
            // No debug token support means no DebugTokens resource.
            messages::resourceNotFound(asyncResp->res, "DebugTokens",
                                       componentId);
        }
        else
        {
            messages::resourceErrorsDetectedFormatError(
                asyncResp->res,
                std::format("{} TrustedComponents {}", chassisId, componentId),
                message);
        }
    }
    else if (std::holds_alternative<unified::TokenStatus>(result))
    {
        auto tokenStatus = std::get<unified::TokenStatus>(result);
        auto& resJson = asyncResp->res.jsonValue;

        resJson["@odata.id"] = std::format(
            "/redfish/v1/Chassis/{}/TrustedComponents/{}/Oem/Nvidia/DebugTokens",
            chassisId, componentId);
        resJson["@odata.type"] =
            "#NvidiaDebugTokenCollection.NvidiaDebugTokenCollection";
        resJson["Name"] =
            std::format("{} TrustedComponents {} Debug Tokens Collection",
                        chassisId, componentId);

        nlohmann::json& members = resJson["Members"];
        members = nlohmann::json::array();
        for (size_t i = 0; i < tokenStatus.tokenTypesSubtypes.size(); ++i)
        {
            nlohmann::json member;
            member["@odata.id"] = std::format(
                "/redfish/v1/Chassis/{}/TrustedComponents/{}/Oem/Nvidia/DebugTokens/{}",
                chassisId, componentId, i);
            members.push_back(std::move(member));
        }

        resJson["Members@odata.count"] = tokenStatus.tokenTypesSubtypes.size();
    }
    else
    {
        messages::internalError(asyncResp->res);
    }
}

inline void handleUnifiedTokenCollection(
    App& app, const crow::Request& req,
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisId, const std::string& componentId)
{
    if (!redfish::setUpRedfishRoute(app, req, asyncResp))
    {
        return;
    }
    validateChassisAndTrustedComponent(
        asyncResp, chassisId, componentId,
        [asyncResp, chassisId, componentId]() {
            unified::action::Handler::startOperation(
                componentId, unified::action::Operation::GetTokenStatus,
                std::monostate(),
                std::bind_front(&tokenCollectionCallback, asyncResp, chassisId,
                                componentId));
        });
}

inline void handleUnifiedTokenStatus(
    App& app, const crow::Request& req,
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisId, const std::string& componentId,
    const std::string& id)
{
    if (!redfish::setUpRedfishRoute(app, req, asyncResp))
    {
        return;
    }
    validateChassisAndTrustedComponent(
        asyncResp, chassisId, componentId,
        [asyncResp, chassisId, componentId, id]() {
            std::optional<uint64_t> parsedTokenId = stringToUint64(id);
            if (!parsedTokenId ||
                *parsedTokenId > std::numeric_limits<uint32_t>::max())
            {
                messages::resourceNotFound(
                    asyncResp->res,
                    std::format(
                        "{} TrustedComponents {} Oem Nvidia DebugTokens",
                        chassisId, componentId),
                    id);
                return;
            }
            uint32_t tokenId = static_cast<uint32_t>(*parsedTokenId);
            unified::action::Handler::startOperation(
                componentId, unified::action::Operation::GetTokenStatus,
                std::monostate(),
                std::bind_front(&tokenStatusCallback, asyncResp, chassisId,
                                componentId, tokenId));
        });
}

inline void handleUnifiedEraseToken(
    App& app, const crow::Request& req,
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisId, const std::string& componentId)
{
    if (!redfish::setUpRedfishRoute(app, req, asyncResp))
    {
        return;
    }
    std::string eraseType;
    std::optional<std::string> tokenType;
    if (!redfish::json_util::readJsonAction(req, asyncResp->res, "EraseType",
                                            eraseType, "TokenType", tokenType))
    {
        return;
    }
    std::string eraseTypeEnum;
    std::string tokenTypeEnum;

    if (eraseType == "TokenType")
    {
        if (!tokenType.has_value())
        {
            messages::actionParameterMissing(
                asyncResp->res, "NvidiaTrustedComponent.EraseToken",
                "TokenType");
            return;
        }
        std::optional<std::string> tokenTypeOpt =
            unified::mapTokenTypeToDbusEnum(*tokenType);
        if (!tokenTypeOpt.has_value())
        {
            BMCWEB_LOG_ERROR("Invalid token type: {}", *tokenType);
            messages::actionParameterValueNotInList(
                asyncResp->res, *tokenType, "TokenType",
                "NvidiaTrustedComponent.EraseToken");
            return;
        }
        eraseTypeEnum = "com.nvidia.DebugToken.Action.EraseType.TokenType";
        tokenTypeEnum = tokenTypeOpt.value();
    }
    else if (eraseType == "EraseAll" ||
             eraseType == "EraseAllAndRatchetCounterIncreased")
    {
        std::optional<std::string> eraseTypeOpt =
            unified::mapEraseTypeToDbusEnum(eraseType);
        if (!eraseTypeOpt.has_value())
        {
            BMCWEB_LOG_ERROR("Failed to map erase type: {}", eraseType);
            messages::actionParameterValueNotInList(
                asyncResp->res, eraseType, "EraseType",
                "NvidiaTrustedComponent.EraseToken");
            return;
        }
        eraseTypeEnum = eraseTypeOpt.value();
        tokenTypeEnum = "com.nvidia.DebugToken.Common.Types.None";
    }
    else
    {
        messages::actionParameterValueNotInList(
            asyncResp->res, eraseType, "EraseType",
            "NvidiaTrustedComponent.EraseToken");
        return;
    }

    validateChassisAndTrustedComponent(
        asyncResp, chassisId, componentId,
        [asyncResp, chassisId, componentId, eraseTypeEnum, tokenTypeEnum]() {
            unified::action::Handler::startOperation(
                componentId, unified::action::Operation::EraseToken,
                std::make_pair(eraseTypeEnum, tokenTypeEnum),
                std::bind_front(&eraseInstallCallback, asyncResp, chassisId,
                                componentId));
        });
}

inline void handleUnifiedGenerateTokenRequest(
    App& app, const crow::Request& req,
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisId, const std::string& componentId)
{
    if (!redfish::setUpRedfishRoute(app, req, asyncResp))
    {
        return;
    }
    validateChassisAndTrustedComponent(
        asyncResp, chassisId, componentId,
        [asyncResp, chassisId, componentId]() {
            unified::spdm_request::Handler::startOperation(
                componentId, TokenType::DebugTokenRequest,
                std::bind_front(&generateTokenRequestCallback, asyncResp,
                                chassisId, componentId));
        });
}

/**
 * @brief Extract and validate TokenFile from multipart form data
 *
 * This function parses the multipart form data to ensure the TokenFile
 * field is present. It uses the parseFormPartName utility to extract
 * form field names and validates that "TokenFile" exists.
 *
 * @param asyncResp Response object for error reporting
 * @param parser Multipart parser containing the parsed form data
 * @return true if TokenFile was found, false otherwise
 */
// Nvidia code starts here
inline std::string extractTokenFile(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::span<const FormPart> multipart)
{
    for (const FormPart& formpart : multipart)
    // Nvidia code ends here
    {
        boost::beast::http::fields::const_iterator it =
            formpart.fields.find("Content-Disposition");
        if (it == formpart.fields.end())
        {
            BMCWEB_LOG_DEBUG("Couldn't find Content-Disposition");
            continue;
        }
        auto formFieldNameOpt = parseFormPartName(it);
        if (!formFieldNameOpt.has_value())
        {
            continue;
        }

        // Nvidia code starts here
        if (formFieldNameOpt.value() != "TokenFile")
        {
            continue;
        }
        return formpart.content;
        // Nvidia code ends here
    }
    BMCWEB_LOG_ERROR("TokenFile form part is missing");
    messages::propertyMissing(asyncResp->res, "TokenFile");
    // Nvidia code starts here
    return "";
    // Nvidia code ends here
}

// Nvidia code starts here
static void installTokenRedfishURLCallback(
    const std::string& tokenFile,
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    // Nvidia code ends here
    const std::string& chassisId, const std::string& componentId,
    const std::string& targetChassisId, bool valid,
    [[maybe_unused]] const std::string& redfishURL)
{
    if (!valid)
    {
        BMCWEB_LOG_ERROR("Failed to get associated redfish URL for {}",
                         chassisId);
        messages::internalError(asyncResp->res);
        return;
    }

    // Nvidia code starts here
    std::shared_ptr<MemoryFD> tlvMemFd;
    try
    {
        tlvMemFd = std::make_shared<MemoryFD>();
        tlvMemFd->writeString(tokenFile);
        if (!tlvMemFd->rewind())
        {
            BMCWEB_LOG_WARNING("Failed to rewind token memfd before install");
        }
        // Nvidia code ends here
    }
    catch (const std::exception& e)
    {
        BMCWEB_LOG_ERROR("Failed to write TLV token data: {}", e.what());
        messages::internalError(asyncResp->res);
        return;
    }

    unified::action::Handler::startOperation(
        targetChassisId, unified::action::Operation::InstallToken, tlvMemFd,
        std::bind_front(&eraseInstallCallback, asyncResp, chassisId,
                        componentId));
}

// Nvidia code starts here
static void installAssociationEndpointCallback(
    const std::string& tokenFile,
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    // Nvidia code ends here
    const std::string& chassisId, const std::string& componentId,
    const std::string& targetChassisId, bool valid,
    const std::string& associationEndpoint)
{
    if (!valid)
    {
        BMCWEB_LOG_ERROR("Failed to get association endpoint for {}",
                         chassisId);
        messages::internalError(asyncResp->res);
        return;
    }
    // Nvidia code starts here
    chassis_utils::getRedfishURL(
        associationEndpoint,
        std::bind_front(&installTokenRedfishURLCallback, tokenFile, asyncResp,
                        chassisId, componentId, targetChassisId));
    // Nvidia code ends here
}

inline void handleUnifiedInstallToken(
    // Nvidia code starts here
    App& app, crow::Request& req,
    // Nvidia code ends here
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisId, const std::string& componentId)
{
    if (!redfish::setUpRedfishRoute(app, req, asyncResp))
    {
        return;
    }
    // Nvidia code starts here
    std::string_view contentType = req.getHeaderValue("Content-Type");
    if (!contentType.starts_with("multipart/form-data"))
    {
        BMCWEB_LOG_DEBUG("Bad content type specified: {}", contentType);
        asyncResp->res.result(boost::beast::http::status::bad_request);
        return;
    }
    std::string tokenFile = extractTokenFile(asyncResp, req.multipart());
    if (tokenFile.empty())
    {
        return;
    }
    // Nvidia code ends here
    validateChassisAndTrustedComponent(
        asyncResp, chassisId, componentId,
        [asyncResp, chassisId, componentId,
         tokenFile = std::move(tokenFile)]() mutable {
            std::string targetChassisId =
                device_prefix::chassisFor(componentId);
            std::string inventoryPath = std::format(
                "/xyz/openbmc_project/inventory/system/chassis/{}/inventory",
                targetChassisId);
            chassis_utils::getAssociationEndpoint(
                inventoryPath,
                std::bind_front(&installAssociationEndpointCallback,
                                std::move(tokenFile), asyncResp, chassisId,
                                componentId, targetChassisId));
        });
}

/**
 * @brief Callback for getSubTree in EraseTokenActionInfo flow
 *
 * Validates that the component has a debug token D-Bus object; on success
 * fills the response with EraseToken ActionInfo JSON; otherwise returns 404.
 *
 * @param asyncResp Response object
 * @param chassisId Chassis identifier
 * @param componentId Trusted component identifier
 * @param ec Error code from getSubTree
 * @param resp GetSubTree response (path to services map)
 */
static void eraseTokenActionInfoComponentCallback(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisId, const std::string& componentId,
    const boost::system::error_code& ec,
    const dbus::utility::MapperGetSubTreeResponse& resp)
{
    if (ec || resp.empty())
    {
        messages::resourceNotFound(asyncResp->res, "TrustedComponent",
                                   componentId);
        return;
    }
    auto component = std::ranges::find_if(resp, [&componentId](const auto& e) {
        return device_prefix::matches(
                   std::filesystem::path(e.first).filename().string(),
                   componentId) &&
               !e.second.empty();
    });
    if (component == resp.end())
    {
        messages::resourceNotFound(asyncResp->res, "TrustedComponent",
                                   componentId);
        return;
    }
    asyncResp->res.jsonValue["@odata.id"] =
        std::format("/redfish/v1/Chassis/{}/TrustedComponents/{}/Oem/Nvidia/"
                    "EraseTokenActionInfo",
                    chassisId, componentId);
    asyncResp->res.jsonValue["@odata.type"] = "#ActionInfo.v1_2_0.ActionInfo";
    asyncResp->res.jsonValue["Id"] = "EraseTokenActionInfo";
    asyncResp->res.jsonValue["Name"] = "EraseTokens Action Info";

    nlohmann::json::array_t parameters;
    nlohmann::json::object_t parameter;
    parameter["Name"] = "EraseType";
    parameter["Required"] = true;
    parameter["DataType"] = "String";
    parameter["AllowableValues"] = {"EraseAll",
                                    "EraseAllAndRatchetCounterIncreased"};
    parameters.emplace_back(std::move(parameter));

    asyncResp->res.jsonValue["Parameters"] = std::move(parameters);

    // The token types differ per device; nsmd publishes the device's list.
    // Without the list the per-type erase is not advertised.
    dbus::utility::getProperty<std::vector<std::string>>(
        component->second.front().first, component->first,
        std::string(debug_token::debugTokenActionIntf), "SupportedTokenTypes",
        [asyncResp](const boost::system::error_code& ec2,
                    const std::vector<std::string>& dbusTypes) {
            if (ec2)
            {
                BMCWEB_LOG_DEBUG("SupportedTokenTypes not read: {}",
                                 ec2.message());
                return;
            }
            nlohmann::json::array_t allowableTypes;
            for (const auto& dbusType : dbusTypes)
            {
                if (auto type = unified::mapDbusEnumToTokenType(dbusType))
                {
                    allowableTypes.emplace_back(*type);
                }
            }
            nlohmann::json& params = asyncResp->res.jsonValue["Parameters"];
            params[0]["AllowableValues"].emplace_back("TokenType");
            nlohmann::json::object_t tokenTypeParam;
            tokenTypeParam["Name"] = "TokenType";
            tokenTypeParam["Required"] = false;
            tokenTypeParam["DataType"] = "String";
            tokenTypeParam["AllowableValues"] = std::move(allowableTypes);
            params.emplace_back(std::move(tokenTypeParam));
        });
}

/**
 * @brief Handles GET request for EraseTokenActionInfo
 *
 * This function returns the ActionInfo resource that describes the parameters
 * for the EraseToken action.
 *
 * @param app Crow app
 * @param req HTTP request
 * @param asyncResp Response object
 * @param chassisId Chassis identifier
 * @param componentId Component identifier
 */
inline void handleEraseTokenActionInfo(
    crow::App& app, const crow::Request& req,
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisId, const std::string& componentId)
{
    if (!redfish::setUpRedfishRoute(app, req, asyncResp))
    {
        return;
    }

    validateChassisAndTrustedComponent(
        asyncResp, chassisId, componentId,
        [asyncResp, chassisId, componentId]() {
            constexpr std::array<std::string_view, 1> interfaces = {
                debug_token::debugTokenStatusIntf};
            dbus::utility::getSubTree(
                std::string(debug_token::debugTokenBasePath), 0, interfaces,
                std::bind_front(&eraseTokenActionInfoComponentCallback,
                                asyncResp, chassisId, componentId));
        });
}

/**
 * @brief Handles GET request for token binary data
 *
 * This function retrieves the cached token data and returns it as an
 * octet-stream. The token data must have been generated previously via the
 * GenerateToken action.
 *
 * @param app Crow app
 * @param req HTTP request
 * @param asyncResp Response object
 * @param chassisId Chassis identifier
 * @param componentId Component identifier
 */
inline void handleTokenDataGet(
    crow::App& app, const crow::Request& req,
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisId, const std::string& componentId)
{
    if (!redfish::setUpRedfishRoute(app, req, asyncResp))
    {
        return;
    }

    std::string cacheKey = std::format("{}:{}", chassisId, componentId);
    auto it = getTokenDataCache().find(cacheKey);

    if (it == getTokenDataCache().end())
    {
        messages::resourceNotFound(
            asyncResp->res, "TokenData",
            std::format("{}/{}", chassisId, componentId));
        return;
    }
    asyncResp->res.addHeader("Content-Type", "application/octet-stream");
    asyncResp->res.addHeader("Content-Transfer-Encoding", "Binary");
    std::string tokenFileString =
        std::string(it->second.begin(), it->second.end());
    asyncResp->res.write(std::move(tokenFileString));
}

} // namespace debug_token

inline void requestRoutesUnifiedDebugToken(App& app)
{
    using namespace debug_token;
    BMCWEB_ROUTE(app, "/redfish/v1/Chassis/<str>/TrustedComponents/<str>"
                      "/Oem/Nvidia/DebugTokens/")
        .privileges(redfish::privileges::getChassis)
        .methods(boost::beast::http::verb::get)(
            std::bind_front(handleUnifiedTokenCollection, std::ref(app)));
    BMCWEB_ROUTE(app, "/redfish/v1/Chassis/<str>/TrustedComponents/<str>"
                      "/Oem/Nvidia/DebugTokens/<str>/")
        .privileges(redfish::privileges::getChassis)
        .methods(boost::beast::http::verb::get)(
            std::bind_front(handleUnifiedTokenStatus, std::ref(app)));
    BMCWEB_ROUTE(app, "/redfish/v1/Chassis/<str>/TrustedComponents/<str>"
                      "/Oem/Nvidia/EraseTokenActionInfo/")
        .privileges(redfish::privileges::getChassis)
        .methods(boost::beast::http::verb::get)(
            std::bind_front(handleEraseTokenActionInfo, std::ref(app)));
    BMCWEB_ROUTE(app, "/redfish/v1/Chassis/<str>/TrustedComponents/<str>"
                      "/token/")
        .privileges(redfish::privileges::getChassis)
        .methods(boost::beast::http::verb::get)(
            std::bind_front(handleTokenDataGet, std::ref(app)));
    BMCWEB_ROUTE(app, "/redfish/v1/Chassis/<str>/TrustedComponents/<str>"
                      "/Actions/Oem/NvidiaTrustedComponent.EraseToken/")
        .privileges(redfish::privileges::postChassis)
        .methods(boost::beast::http::verb::post)(
            std::bind_front(handleUnifiedEraseToken, std::ref(app)));
    BMCWEB_ROUTE(app, "/redfish/v1/Chassis/<str>/TrustedComponents/<str>"
                      "/Actions/Oem/NvidiaTrustedComponent.GenerateToken/")
        .privileges(redfish::privileges::postChassis)
        .methods(boost::beast::http::verb::post)(
            std::bind_front(handleUnifiedGenerateTokenRequest, std::ref(app)));
    BMCWEB_ROUTE(app, "/redfish/v1/Chassis/<str>/TrustedComponents/<str>"
                      "/install-token/")
        .privileges(redfish::privileges::postChassis)
        .methods(boost::beast::http::verb::post)(
            std::bind_front(handleUnifiedInstallToken, std::ref(app)));
}

} // namespace redfish
