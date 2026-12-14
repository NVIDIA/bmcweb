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

#include "bmcweb_config.h"

#include "http/parsing.hpp"
#include "nvidia_dbus_utility.hpp"
#include "nvidia_trusted_component_oem.hpp"
#include "nvidia_trusted_components.hpp"
#include "utils/certificate_utils.hpp"
#include "utils/nvidia_device_prefix.hpp"
#include "utils/trusted_component_utils.hpp"

#include <app.hpp>
#include <boost/url/format.hpp>
#include <query.hpp>
#include <registries/privilege_registry.hpp>
#include <utils/chassis_utils.hpp>
#include <utils/collection.hpp>
#include <utils/dbus_utils.hpp>
#include <utils/json_utils.hpp>
#include <utils/nvidia_time_utils.hpp>
#include <utils/redfish_response_utils.hpp>
#include <utils/time_utils.hpp>

#include <functional>
#include <iostream>
#include <map>
#include <optional>
#include <regex>
#include <unordered_map>
#include <variant>
#include <vector>

namespace redfish
{

using ChassisAssociatedEndpointCallback =
    std::function<void(const std::string& endpoint, bool exists,
                       const std::optional<std::string>& chassisPath)>;

static void isComponentEnabled(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const dbus::utility::MapperGetSubTreeResponse& subtree,
    const std::string& endpoint, const bool& isCollection,
    const std::function<void()>& callback);

const std::array<std::string_view, 1> trustedComponentInterfaces = {
    "xyz.openbmc_project.Inventory.Item.TrustedComponent"};

/**
 * @brief Structure to hold certificate-related data
 */
struct CertificateData
{
    std::optional<std::string> certString;
    std::optional<std::vector<std::string>> keyUsage;
    std::optional<std::string> issuer;
    std::optional<std::string> subject;
    std::optional<uint64_t> notAfter;
    std::optional<uint64_t> notBefore;
};

/** Discover the chassis responders and responders for all associated drives. */
inline void queryChassisAssociatedEndpoint(
    const std::string& chassisPath, const std::string& chassisID,
    std::function<void(const std::vector<std::string>&)> callback)
{
    dbus::utility::getAssociationEndPoints(
        chassisPath + "/associated_chassis",
        [chassisID, callback = std::move(callback)](
            const boost::system::error_code& ec,
            const dbus::utility::MapperEndPoints& endpoints) mutable {
            std::vector<std::string> chassisEndpoints;
            if (!ec)
            {
                chassisEndpoints = endpoints;
            }
            constexpr std::array<std::string_view, 1> driveInterfaces = {
                chassis_utils::driveInvIntf};
            dbus::utility::getAssociatedSubTreePathsById(
                chassisID, "/xyz/openbmc_project/inventory", chassisInterfaces,
                "drive", driveInterfaces,
                [chassisEndpoints = std::move(chassisEndpoints),
                 callback = std::move(callback)](
                    const boost::system::error_code& driveEc,
                    const dbus::utility::MapperGetSubTreePathsResponse&
                        drivePaths) mutable {
                    if (driveEc)
                    {
                        callback(chassisEndpoints);
                        return;
                    }
                    trusted_component_utils::collectEndpoints(
                        chassisEndpoints, drivePaths,
                        [](const std::string& drivePath, auto completion) {
                            dbus::utility::getAssociationEndPoints(
                                drivePath + "/spdm_responder_object",
                                [completion = std::move(completion)](
                                    const boost::system::error_code&
                                        responderEc,
                                    const dbus::utility::MapperEndPoints&
                                        responders) {
                                    completion(responderEc
                                                   ? std::vector<std::string>{}
                                                   : responders);
                                });
                        },
                        callback);
                });
        });
}

/** Select the requested responder; omit componentID when checking existence. */
inline void getChassisAssociatedEndpoint(
    const std::string& chassisID, ChassisAssociatedEndpointCallback callback,
    const std::optional<std::string>& knownChassisPath = std::nullopt,
    const std::string& componentID = {})
{
    auto onChassisPath =
        [chassisID, callback = std::move(callback),
         componentID](const std::optional<std::string>& chassisPath) mutable {
            if (!chassisPath)
            {
                callback("", false, std::nullopt);
                return;
            }
            queryChassisAssociatedEndpoint(
                *chassisPath, chassisID,
                [callback = std::move(callback), componentID,
                 chassisPath](const std::vector<std::string>& endpoints) {
                    const std::string endpoint =
                        trusted_component_utils::selectEndpoint(
                            endpoints, componentID, device_prefix::prefix());
                    callback(endpoint, !endpoint.empty(), chassisPath);
                });
        };
    if (knownChassisPath)
    {
        onChassisPath(knownChassisPath);
        return;
    }
    chassis_utils::tryGetValidChassisPath(chassisID, std::move(onChassisPath));
}

/**
 * @brief Helper function to check if TPM components exist and add
 * TrustedComponents link
 * @param asyncResp Response object
 * @param chassisID ID of the chassis
 * @param validChassisPath Valid chassis path for TPM discovery
 */
inline void checkTPMComponentsAndAddLink(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisID,
    const std::optional<std::string>& validChassisPath)
{
    if (!validChassisPath)
    {
        return;
    }

    dbus::utility::getSubTree(
        *validChassisPath, static_cast<int32_t>(0), trustedComponentInterfaces,
        [asyncResp,
         chassisID](const boost::system::error_code& ec,
                    const dbus::utility::MapperGetSubTreeResponse& subtree) {
            if (!ec && !subtree.empty())
            {
                asyncResp->res.jsonValue["TrustedComponents"]["@odata.id"] =
                    boost::urls::format(
                        "/redfish/v1/Chassis/{}/TrustedComponents", chassisID);
            }
        });
}

/**
 * @brief Validates if a component ID follows the required format and matches
 * the endpoint
 * @param componentID The component ID to validate
 * @param endpoint The endpoint to compare against
 * @param asyncResp Response object
 * @return true if the component ID is valid and matches the endpoint, false
 * otherwise
 */
static bool validateComponentID(
    const std::string& componentID, const std::string& endpoint,
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp)
{
    const std::string& endpointComponent =
        std::filesystem::path(endpoint).filename().string();
    if (endpointComponent.empty())
    {
        BMCWEB_LOG_ERROR("Invalid endpoint format: {}", endpoint);
        messages::resourceNotFound(asyncResp->res, "TrustedComponent",
                                   componentID);
        return false;
    }

    if (!device_prefix::matches(endpointComponent, componentID))
    {
        BMCWEB_LOG_ERROR("Component ID mismatch. Expected: {}, Got: {}",
                         endpointComponent, componentID);
        messages::resourceNotFound(asyncResp->res, "TrustedComponent",
                                   componentID);
        return false;
    }

    return true;
}

/**
 * @brief Validates that a trusted component belongs to a chassis
 *
 * Confirms the chassis exists, that it has an associated TrustedComponent,
 * and that the component named in the URI is that component, invoking
 * onSuccess only when all three hold. Sub-resources under
 * /Chassis/{id}/TrustedComponents/{id} must call this before any
 * capability lookup: without the chassis-to-component pairing check a
 * sub-resource is reachable under any valid chassis as long as the
 * component leaf name resolves on D-Bus, and an identifier that resolves
 * to nothing is reported as an unsupported capability rather than as a
 * resource that does not exist.
 *
 * @param asyncResp Async response object for error reporting
 * @param chassisId The chassis identifier to validate
 * @param componentId The trusted component identifier to validate
 * @param onSuccess Callback invoked only if every check passes
 */
inline void validateChassisAndTrustedComponent(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisId, const std::string& componentId,
    std::function<void()> onSuccess)
{
    if (componentId.empty())
    {
        BMCWEB_LOG_ERROR("TrustedComponent validation: componentId is empty");
        messages::resourceNotFound(asyncResp->res, "TrustedComponent",
                                   componentId);
        return;
    }

    getChassisAssociatedEndpoint(
        chassisId,
        [asyncResp, chassisId, componentId, onSuccess = std::move(onSuccess)](
            const std::string& endpoint, bool exists,
            const std::optional<std::string>& chassisPath) mutable {
            if (!chassisPath)
            {
                messages::resourceNotFound(asyncResp->res, "Chassis",
                                           chassisId);
                return;
            }
            if (!exists)
            {
                BMCWEB_LOG_DEBUG(
                    "TrustedComponent validation: chassis '{}' has no associated TrustedComponent",
                    chassisId);
                messages::resourceNotFound(asyncResp->res, "TrustedComponent",
                                           componentId);
                return;
            }
            if (!validateComponentID(componentId, endpoint, asyncResp))
            {
                // validateComponentID has already written a 404
                return;
            }
            onSuccess();
        },
        std::nullopt, componentId);
}

/**
 * @brief Fetches all properties for a trusted component
 * @param asyncResp Response object to update with fetched data
 * @param service D-Bus service name
 * @param path D-Bus object path
 * @param interface D-Bus interface to retrieve properties from
 */
inline void trustedComponentGetAllProperties(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& service, const std::string& path,
    const std::string& interface)
{
    dbus::utility::getAllProperties(
        service, path, interface,
        [asyncResp](const boost::system::error_code& ec,
                    const dbus::utility::DBusPropertiesMap& propertiesList) {
            if (ec)
            {
                BMCWEB_LOG_ERROR(
                    "DBUS response error for trustedComponent properties");
                messages::internalError(asyncResp->res);
                return;
            }
            for (const auto& [propertyName, propertyVariant] : propertiesList)
            {
                const std::string* value =
                    std::get_if<std::string>(&propertyVariant);
                if (propertyName == "Manufacturer")
                {
                    mapValidOrNull(asyncResp->res.jsonValue, "Manufacturer",
                                   value);
                }
                else if (propertyName == "PrettyName")
                {
                    mapValidOrNull(asyncResp->res.jsonValue, "Description",
                                   value);
                }
                else if (propertyName == "Version")
                {
                    mapValidOrNull(asyncResp->res.jsonValue, "FirmwareVersion",
                                   value);
                }
            }
        });
}

/**
 * @brief Handles TPM implementation of GET requests for TrustedComponents
 * collection
 * @param asyncResp Response object
 * @param chassisID ID of the chassis containing trusted components
 * @param validChassisPath Valid path to the chassis
 * @param memberArray JSON array to add members to
 */
inline void handleTpmComponentsCollectionGet(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisID,
    const std::optional<std::string>& validChassisPath,
    nlohmann::json& memberArray)
{
    if (!validChassisPath.has_value())
    {
        BMCWEB_LOG_ERROR("validChassisPath is not set");
        messages::internalError(asyncResp->res);
        return;
    }

    dbus::utility::getSubTree(
        *validChassisPath, static_cast<int32_t>(0), trustedComponentInterfaces,
        [asyncResp, chassisID,
         &memberArray](const boost::system::error_code& ec,
                       const dbus::utility::MapperGetSubTreeResponse& subtree) {
            if (ec)
            {
                BMCWEB_LOG_ERROR("Failed to get TPM components: {}",
                                 ec.message());
                return;
            }

            for (const auto& [path, services] : subtree)
            {
                sdbusplus::object_path objPath(path);
                const std::string componentID = objPath.filename();
                if (componentID.empty())
                {
                    continue;
                }

                std::string odataId = "/redfish/v1/Chassis/";
                odataId += chassisID;
                odataId += "/TrustedComponents/";
                odataId += componentID;
                memberArray.push_back({{"@odata.id", odataId}});
                asyncResp->res.jsonValue["Members@odata.count"] =
                    memberArray.size();
            }
        });
}

/**
 * @brief Updates the collection with TPM components
 * @param asyncResp Response object
 * @param chassisID ID of the chassis containing trusted components
 * @param validChassisPath Valid path to the chassis
 * @param memberArray JSON array to add members to
 */
inline void updateTPMCollection(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisID,
    const std::optional<std::string>& validChassisPath,
    nlohmann::json& memberArray)
{
    if (!validChassisPath.has_value())
    {
        BMCWEB_LOG_ERROR("validChassisPath is not set");
        messages::internalError(asyncResp->res);
        return;
    }

    dbus::utility::getSubTree(
        *validChassisPath, static_cast<int32_t>(0), trustedComponentInterfaces,
        [asyncResp, chassisID, validChassisPath,
         &memberArray](const boost::system::error_code& ec,
                       const dbus::utility::MapperGetSubTreeResponse& subtree) {
            if (ec)
            {
                BMCWEB_LOG_INFO("Failed to get TPM components: {}",
                                ec.message());
                return;
            }
            bool foundComponents = false;
            for (const auto& [path, services] : subtree)
            {
                sdbusplus::object_path objPath(path);
                const std::string componentID = objPath.filename();
                if (componentID.empty())
                {
                    continue;
                }

                foundComponents = true;
                std::string odataId = "/redfish/v1/Chassis/";
                odataId += chassisID;
                odataId += "/TrustedComponents/";
                odataId += componentID;
                memberArray.push_back({{"@odata.id", odataId}});
                asyncResp->res.jsonValue["Members@odata.count"] =
                    memberArray.size();
            }

            if (!foundComponents)
            {
                // No TPM components found, return 404
                asyncResp->res.jsonValue.clear();
                messages::resourceNotFound(asyncResp->res, "TrustedComponent",
                                           chassisID);
            }
        });
}

/**
 * @brief Updates the collection with SPDM trusted components
 * @param asyncResp Response object
 * @param chassisID ID of the chassis containing trusted components
 * @param endpoints Associated responders to include when available
 * @param memberArray JSON array to add members to
 */
inline void updateSPDMTrustedComponents(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisID, const std::vector<std::string>& endpoints,
    nlohmann::json& memberArray)
{
    constexpr std::array<std::string_view, 1> interfaces = {
        "xyz.openbmc_project.SPDM.Responder"};

    dbus::utility::getSubTree(
        "/xyz/openbmc_project/SPDM", 0, interfaces,
        [asyncResp, chassisID, endpoints,
         &memberArray](const boost::system::error_code& ec,
                       const dbus::utility::MapperGetSubTreeResponse& subtree) {
            if (ec)
            {
                BMCWEB_LOG_ERROR("Failed to get SPDM subtree: {}", ec);
                messages::internalError(asyncResp->res);
                return;
            }
            std::vector<std::string> available;
            for (const auto& [path, services] : subtree)
            {
                if (!services.empty())
                {
                    available.push_back(path);
                }
            }
            for (const std::string& endpoint :
                 trusted_component_utils::matchingEndpoints(endpoints,
                                                            available))
            {
                const std::string componentID =
                    trusted_component_utils::componentId(
                        endpoint, device_prefix::prefix());
                memberArray.push_back(
                    {{"@odata.id",
                      boost::urls::format(
                          "/redfish/v1/Chassis/{}/TrustedComponents/{}",
                          chassisID, componentID)}});
            }
            asyncResp->res.jsonValue["Members@odata.count"] =
                memberArray.size();
        });
}

/**
 * @brief Updates the collection with TPM trusted components
 * @param asyncResp Response object
 * @param chassisID ID of the chassis containing trusted components
 */
inline void setupTrustedComponentsResponse(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisID)
{
    const std::string collectionPath =
        "/redfish/v1/Chassis/" + chassisID + "/TrustedComponents";
    asyncResp->res.jsonValue["@odata.id"] = collectionPath;
    asyncResp->res.jsonValue["@odata.type"] =
        "#TrustedComponentCollection.TrustedComponentCollection";
    asyncResp->res.jsonValue["Name"] = chassisID + "_TrustedComponents";
    asyncResp->res.jsonValue["Members"] = nlohmann::json::array();
    asyncResp->res.jsonValue["Members@odata.count"] = 0;
}

/**
 * @brief Handles GET requests for TrustedComponents collection
 * @param app Crow app
 * @param req HTTP request
 * @param asyncResp Response object
 * @param chassisID ID of the chassis containing trusted components
 */
inline void handleTrustedComponentsCollectionGet(
    crow::App& app, const crow::Request& req,
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisID)
{
    if (!redfish::setUpRedfishRoute(app, req, asyncResp))
    {
        return;
    }
    chassis_utils::tryGetValidChassisPath(
        chassisID,
        [asyncResp, chassisID](const std::optional<std::string>& chassisPath) {
            if (!chassisPath)
            {
                messages::resourceNotFound(asyncResp->res, "Chassis",
                                           chassisID);
                return;
            }
            queryChassisAssociatedEndpoint(
                *chassisPath, chassisID,
                [asyncResp, chassisID,
                 chassisPath](const std::vector<std::string>& endpoints) {
                    setupTrustedComponentsResponse(asyncResp, chassisID);
                    nlohmann::json& memberArray =
                        asyncResp->res.jsonValue["Members"];
                    if (endpoints.empty())
                    {
                        updateTPMCollection(asyncResp, chassisID, chassisPath,
                                            memberArray);
                        return;
                    }
                    updateSPDMTrustedComponents(asyncResp, chassisID, endpoints,
                                                memberArray);
                });
        });
}

/**
 * @brief Fetches location properties for a trusted component
 * @param asyncResp Response object
 * @param endpoint Endpoint to fetch location properties from
 */
inline void fetchTrustedComponentLocation(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& endpoint)
{
    constexpr std::array<std::string_view, 1> locIfaces = {
        "xyz.openbmc_project.Inventory.Decorator.Location"};

    dbus::utility::getDbusObject(
        endpoint, locIfaces,
        [asyncResp, endpoint](const boost::system::error_code& ec,
                              const dbus::utility::MapperGetObject& object) {
            if (ec || object.empty())
            {
                BMCWEB_LOG_DEBUG("No Location decorator on {} (ec={})",
                                 endpoint, ec);
                return;
            }
            chassis_utils::getChassisLocationType(
                asyncResp, object.begin()->first, endpoint);
        });
}

/**
 * @brief Fetches inventory properties for a trusted component
 * @param asyncResp Response object
 * @param chassisID ID of the chassis
 * @param componentID ID of the component
 * @param inventoryPath D-Bus path to the inventory object
 */
inline void fetchInventoryProperties(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisID, const std::string& componentInventoryPath)
{
    if (chassisID.empty() || componentInventoryPath.empty())
    {
        BMCWEB_LOG_ERROR(
            "Invalid input parameters for fetchInventoryProperties");
        messages::internalError(asyncResp->res);
        return;
    }

    const std::array<std::string_view, 1> interfaces = {
        "xyz.openbmc_project.Inventory.Decorator.Asset"};

    dbus::utility::getDbusObject(
        componentInventoryPath, interfaces,
        [asyncResp, chassisID, componentInventoryPath](
            const boost::system::error_code ec,
            const std::vector<std::pair<std::string, std::vector<std::string>>>&
                servicesToInterfaces) {
            if (ec)
            {
                BMCWEB_LOG_ERROR("ObjectMapper GetObject error for {}: {}",
                                 componentInventoryPath, ec);
                messages::internalError(asyncResp->res);
                return;
            }

            if (servicesToInterfaces.empty())
            {
                BMCWEB_LOG_ERROR("No services found for path: {}",
                                 componentInventoryPath);
                messages::internalError(asyncResp->res);
                return;
            }

            const std::string& service = servicesToInterfaces[0].first;

            dbus::utility::getAllProperties(
                service, componentInventoryPath, "",
                [asyncResp, chassisID, service, componentInventoryPath](
                    const boost::system::error_code ecInv,
                    const dbus::utility::DBusPropertiesMap& props) {
                    if (ecInv)
                    {
                        BMCWEB_LOG_ERROR(
                            "GetAll inventory properties failed for service {} path {}: {}",
                            service, componentInventoryPath, ecInv);
                        messages::internalError(asyncResp->res);
                        return;
                    }

                    for (const auto& [propName, propVal] : props)
                    {
                        if (const std::string* sVal =
                                std::get_if<std::string>(&propVal))
                        {
                            if (propName == "Manufacturer" ||
                                propName == "SerialNumber")
                            {
                                mapValidOrNull(asyncResp->res.jsonValue,
                                               propName, sVal);
                            }
                            else if (propName == "UUID")
                            {
                                asyncResp->res.jsonValue["UUID"] = *sVal;
                            }
                        }
                    }
                });
        });
}

/**
 * @brief Sets up Links section for a trusted component
 * @param asyncResp Response object
 * @param spdmObjectPath D-Bus path to the SPDM responder object
 * @param componentInventoryPath D-Bus path to the inventory object
 */
inline void fetchTrustedComponentLinks(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& spdmObjectPath,
    const std::string& componentInventoryPath)
{
    const std::string& endpointComponent =
        std::filesystem::path(spdmObjectPath).filename().string();
    asyncResp->res.jsonValue["Links"]["ComponentIntegrity"] = {
        {{"@odata.id", "/redfish/v1/ComponentIntegrity/" + endpointComponent}}};

    std::string objPath = componentInventoryPath + "/inventory";

    chassis_utils::getAssociationEndpoint(objPath, [objPath, asyncResp](
                                                       const bool& status,
                                                       const std::string& ep) {
        if (!status)
        {
            BMCWEB_LOG_DEBUG("Unable to get the association endpoint for {}",
                             objPath);
            nlohmann::json& componentsProtectedArray =
                asyncResp->res.jsonValue["Links"]["ComponentsProtected"];
            componentsProtectedArray = nlohmann::json::array();

            return;
        }

        chassis_utils::getRedfishURL(ep, [ep,
                                          asyncResp](const bool& urlStatus,
                                                     const std::string& url) {
            nlohmann::json& componentsProtectedArray =
                asyncResp->res.jsonValue["Links"]["ComponentsProtected"];
            componentsProtectedArray = nlohmann::json::array();

            if (!urlStatus)
            {
                BMCWEB_LOG_DEBUG("Unable to get the Redfish URL for {}", ep);
                return;
            }

            componentsProtectedArray.push_back({{"@odata.id", url}});

            if (asyncResp->res.jsonValue.contains("TrustedComponentType") &&
                asyncResp->res.jsonValue["TrustedComponentType"] ==
                    "Integrated")
            {
                asyncResp->res.jsonValue["Links"]["IntegratedInto"] =
                    asyncResp->res.jsonValue["Links"]["ComponentsProtected"][0];
            }
        });
    });
}

/**
 * @brief Fetches associations for a trusted component
 * @param asyncResp Response object
 * @param chassisID ID of the chassis
 * @param componentID ID of the component
 * @param spdmService D-Bus service name
 * @param spdmPath D-Bus path to the component
 */
inline void fetchAssociations(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisID, const std::string& componentID,
    const std::string& spdmService, const std::string& spdmPath)
{
    if (chassisID.empty() || componentID.empty() || spdmService.empty() ||
        spdmPath.empty())
    {
        BMCWEB_LOG_ERROR("Invalid input parameters for fetchAssociations");
        messages::internalError(asyncResp->res);
        return;
    }

    std::string inventoryObjectPath = spdmPath + "/inventory_object";
    chassis_utils::getAssociationEndpoint(
        inventoryObjectPath,
        [asyncResp, chassisID, componentID, spdmService,
         spdmPath](const bool& status, const std::string& endpoint) {
            if (!status)
            {
                BMCWEB_LOG_ERROR("No 'inventory_object' association found");
                messages::internalError(asyncResp->res);
                return;
            }

            fetchTrustedComponentLocation(asyncResp, endpoint);
            fetchInventoryProperties(asyncResp, chassisID, endpoint);
            fetchTrustedComponentLinks(asyncResp, spdmPath, endpoint);
            // Nvidia Added Code Start
            addTrustedComponentOemProperties(asyncResp, chassisID, componentID);
            addDOTURISupport(asyncResp, chassisID, componentID);
            // Nvidia Added Code End
        });
}

/**
 * @brief Fetches component type and associations for a trusted component
 * @param asyncResp Response object
 * @param chassisID ID of the chassis
 * @param componentID ID of the component
 * @param services Available D-Bus services and interfaces
 */
inline void fetchComponentTypeAndAssociations(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisID, const std::string& endpoint,
    const std::string& componentID,
    const std::vector<std::pair<std::string, std::vector<std::string>>>&
        services)
{
    if (chassisID.empty() || componentID.empty() || services.empty() ||
        endpoint.empty())
    {
        BMCWEB_LOG_ERROR(
            "Invalid input parameters for fetchComponentTypeAndAssociations");
        messages::internalError(asyncResp->res);
        return;
    }

    const std::string& spdmService = services.front().first;
    std::string spdmPath = "/xyz/openbmc_project/SPDM/";
    spdmPath.append(endpoint);

    if (spdmService.empty())
    {
        BMCWEB_LOG_ERROR("Empty service name in services vector");
        messages::internalError(asyncResp->res);
        return;
    }

    dbus::utility::getProperty<std::string>(
        spdmService, spdmPath,
        "xyz.openbmc_project.Inventory.Item.TrustedComponent",
        "TrustedComponentType",
        [asyncResp, chassisID, componentID, spdmService,
         spdmPath](const boost::system::error_code ecType,
                   const std::string& typeVal) {
            if (ecType)
            {
                BMCWEB_LOG_ERROR("Error reading property 'Type': {}", ecType);
                messages::internalError(asyncResp->res);
                return;
            }

            size_t pos = typeVal.rfind('.');
            if (pos != std::string::npos && pos + 1 < typeVal.size())
            {
                asyncResp->res.jsonValue["TrustedComponentType"] =
                    typeVal.substr(pos + 1);
            }
            else
            {
                asyncResp->res.jsonValue["TrustedComponentType"] = typeVal;
            }

            asyncResp->res.jsonValue["Certificates"]["@odata.id"] =
                "/redfish/v1/Chassis/" + chassisID + "/TrustedComponents/" +
                componentID + "/Certificates";

            fetchAssociations(asyncResp, chassisID, componentID, spdmService,
                              spdmPath);
        });
}

/**
 * @brief Prepares the response structure for a trusted component
 * @param asyncResp Response object
 * @param chassisID ID of the chassis
 * @param componentID ID of the component
 * @param services Available D-Bus services and interfaces
 */
inline void finalizeTrustedComponent(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisID, const std::string& componentID,
    const std::string& endpoint,
    const std::vector<std::pair<std::string, std::vector<std::string>>>&
        services)
{
    if (chassisID.empty() || componentID.empty() || services.empty())
    {
        BMCWEB_LOG_ERROR(
            "Invalid input parameters for finalizeTrustedComponent");
        messages::internalError(asyncResp->res);
        return;
    }

    asyncResp->res.jsonValue["@odata.type"] =
        "#TrustedComponent.v1_4_0.TrustedComponent";
    asyncResp->res.jsonValue["@odata.id"] = "/redfish/v1/Chassis/" + chassisID +
                                            "/TrustedComponents/" + componentID;
    asyncResp->res.jsonValue["Id"] = componentID;
    asyncResp->res.jsonValue["Name"] =
        chassisID + " TrustedComponents " + componentID;
    fetchComponentTypeAndAssociations(asyncResp, chassisID, endpoint,
                                      componentID, services);
}

/**
 * @brief Handles TPM implementation of GET request for a specific
 * TrustedComponent
 * @param asyncResp Response object
 * @param chassisID ID of the chassis
 * @param componentID ID of the component
 * @param endpoint Endpoint of the component
 */
inline void handleTpmComponentGet(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisID, const std::string& componentID,
    const std::string& endpoint)
{
    redfish::chassis_utils::getValidChassisPath(
        asyncResp, chassisID,
        [asyncResp, chassisID, componentID,
         endpoint](const std::optional<std::string>& validChassisPath) {
            if (!validChassisPath)
            {
                BMCWEB_LOG_ERROR("Cannot get validChassisPath");
                messages::internalError(asyncResp->res);
                return;
            }
            dbus::utility::getSubTree(
                *validChassisPath, static_cast<int32_t>(0),
                trustedComponentInterfaces,
                [asyncResp, chassisID, componentID](
                    const boost::system::error_code& ec,
                    const dbus::utility::MapperGetSubTreeResponse& subtree) {
                    if (ec)
                    {
                        BMCWEB_LOG_ERROR("error_code = {}", ec);
                        BMCWEB_LOG_ERROR("error msg = {}", ec.message());
                        messages::internalError(asyncResp->res);
                        return;
                    }

                    for (const auto& [path, services] : subtree)
                    {
                        sdbusplus::object_path opath(path);
                        std::string componentName = opath.filename();
                        if (componentName != componentID)
                        {
                            continue;
                        }

                        asyncResp->res.jsonValue["@odata.type"] =
                            "#TrustedComponent.v1_4_0.TrustedComponent";
                        asyncResp->res.jsonValue["@odata.id"] =
                            std::string("/redfish/v1/Chassis/")
                                .append(chassisID)
                                .append("/TrustedComponents/")
                                .append(componentID);
                        asyncResp->res.jsonValue["Id"] = componentID;
                        asyncResp->res.jsonValue["Name"] = componentID;
                        nvidia::addTpmComponentProperties(asyncResp, chassisID,
                                                          componentID);
                        for (const auto& [service, interfaces] : services)
                        {
                            for (const auto& interface : interfaces)
                            {
                                nvidia::getTpmInterfaceProperties(
                                    asyncResp, service, path, interface);
                                if (interface ==
                                        "xyz.openbmc_project.Inventory.Decorator.Asset" ||
                                    interface ==
                                        "xyz.openbmc_project.Inventory.Item" ||
                                    interface ==
                                        "xyz.openbmc_project.Software.Version")
                                {
                                    trustedComponentGetAllProperties(
                                        asyncResp, service, path, interface);
                                }
                            }
                        }
                        return;
                    }

                    messages::resourceNotFound(asyncResp->res,
                                               "TrustedComponent", componentID);
                });
        });
}

/**
 * @brief Constructs the complete certificate response in Redfish format
 *
 * This function builds the final certificate response by combining SPDM
 * responder properties (like slot information) with certificate details. It
 * formats all certificate data into the proper Redfish JSON structure.
 *
 * @param req The HTTP request object
 * @param asyncResp The asynchronous response object to populate
 * @param chassisID The ID of the chassis containing the component
 * @param componentID The ID of the trusted component
 * @param certificateID The ID of the certificate being processed
 * @param certPath The D-Bus path to the certificate object
 * @param spdmService The D-Bus service that owns the SPDM responder
 * @param certData Structure containing all certificate-related data
 */
static void constructCertificateResponse(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisID, const std::string& componentID,
    const std::string& certificateID, const std::string& certPath,
    const std::string& spdmService, const CertificateData& certData)
{
    dbus::utility::getAllProperties(
        spdmService, certPath, "xyz.openbmc_project.SPDM.Responder",
        [asyncResp, chassisID, componentID, certificateID, certPath,
         certData](const boost::system::error_code& ec,
                   const dbus::utility::DBusPropertiesMap& responderProps) {
            if (ec)
            {
                BMCWEB_LOG_ERROR(
                    "DBUS response error for Responder interface: {}", ec);
                messages::internalError(asyncResp->res);
                return;
            }

            const uint8_t* slot = nullptr;
            auto itSlot =
                std::ranges::find_if(responderProps, [](const auto& property) {
                    return property.first == "Slot";
                });
            if (itSlot != responderProps.end())
            {
                slot = std::get_if<uint8_t>(&itSlot->second);
                if (slot != nullptr)
                {
                    BMCWEB_LOG_DEBUG("Slot ID:{}", *slot);
                }
            }

            asyncResp->res.jsonValue = {
                {"@odata.id",
                 "/redfish/v1/Chassis/" + chassisID + "/TrustedComponents/" +
                     componentID + "/Certificates/" + certificateID},
                {"@odata.type", "#Certificate.v1_5_0.Certificate"},
                {"Id", certificateID},
                {"Name", componentID + "_Certificate_" + certificateID},
                {"CertificateType", "PEMchain"},
                {"CertificateUsageTypes", nlohmann::json::array({"Device"})}};

            if (certData.certString.has_value())
            {
                asyncResp->res.jsonValue["CertificateString"] =
                    certData.certString.value();
            }

            if (slot != nullptr)
            {
                asyncResp->res.jsonValue["SPDM"] = {{"SlotId", *slot}};
            }

            if (certData.keyUsage.has_value() &&
                !certData.keyUsage.value().empty())
            {
                asyncResp->res.jsonValue["KeyUsage"] =
                    certData.keyUsage.value();
            }

            if (certData.issuer.has_value())
            {
                cert_utils::updateCertIssuerOrSubject(
                    asyncResp->res.jsonValue["Issuer"],
                    certData.issuer.value());
            }

            if (certData.subject.has_value())
            {
                cert_utils::updateCertIssuerOrSubject(
                    asyncResp->res.jsonValue["Subject"],
                    certData.subject.value());
            }

            if (certData.notAfter.has_value() && certData.notAfter.value() != 0)
            {
                asyncResp->res.jsonValue["ValidNotAfter"] =
                    redfish::time_utils::getDateTimeUintMs(
                        certData.notAfter.value());
            }

            if (certData.notBefore.has_value() &&
                certData.notBefore.value() != 0)
            {
                asyncResp->res.jsonValue["ValidNotBefore"] =
                    redfish::time_utils::getDateTimeUintMs(
                        certData.notBefore.value());
            }
        });
}

/**
 * @brief Handles the certificate properties from D-Bus
 *
 * This function processes the certificate properties retrieved from D-Bus and
 * extracts key information such as the certificate string, key usage, issuer,
 * subject, and validity dates. It validates the properties and prepares them
 * for the response.
 *
 * @param req The HTTP request object
 * @param asyncResp The asynchronous response object to populate with
 * certificate data
 * @param chassisID The ID of the chassis containing the component
 * @param componentID The ID of the trusted component
 * @param certificateID The ID of the certificate being processed
 * @param certPath The D-Bus path to the certificate object
 * @param spdmService The D-Bus service that owns the SPDM responder
 * @param ec Error code from the D-Bus call
 * @param certProps Map of certificate properties retrieved from D-Bus
 * @param certData Structure to store the processed certificate data
 */
static void handleCertificateProperties(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisID, const std::string& componentID,
    const std::string& certificateID, const std::string& certPath,
    const std::string& spdmService, const boost::system::error_code& ec,
    const dbus::utility::DBusPropertiesMap& certProps,
    CertificateData& certData)
{
    if (ec)
    {
        BMCWEB_LOG_ERROR("DBUS response error for Certificate interface: {}",
                         ec);
        messages::internalError(asyncResp->res);
        return;
    }

    auto itCertString =
        std::ranges::find_if(certProps, [](const auto& property) {
            return property.first == "CertificateString";
        });
    if (itCertString == certProps.end())
    {
        BMCWEB_LOG_ERROR(
            "CertificateString property not found for component: {}",
            componentID);
        messages::resourceNotFound(asyncResp->res, "Certificate",
                                   certificateID);
        return;
    }
    const auto* certificateString =
        std::get_if<std::string>(&itCertString->second);
    if (certificateString == nullptr)
    {
        BMCWEB_LOG_ERROR(
            "CertificateString property has wrong type for component: {}",
            componentID);
        messages::internalError(asyncResp->res);
        return;
    }
    certData.certString = *certificateString;

    auto itKeyUsage = std::ranges::find_if(certProps, [](const auto& property) {
        return property.first == "KeyUsage";
    });
    if (itKeyUsage != certProps.end())
    {
        if (const auto* value =
                std::get_if<std::vector<std::string>>(&itKeyUsage->second))
        {
            certData.keyUsage = *value;
        }
    }

    auto itIssuer = std::ranges::find_if(certProps, [](const auto& property) {
        return property.first == "Issuer";
    });
    if (itIssuer != certProps.end())
    {
        if (const auto* value = std::get_if<std::string>(&itIssuer->second))
        {
            certData.issuer = *value;
        }
    }

    auto itSubject = std::ranges::find_if(certProps, [](const auto& property) {
        return property.first == "Subject";
    });
    if (itSubject != certProps.end())
    {
        if (const auto* value = std::get_if<std::string>(&itSubject->second))
        {
            certData.subject = *value;
        }
    }

    auto itValidNotAfter =
        std::ranges::find_if(certProps, [](const auto& property) {
            return property.first == "ValidNotAfter";
        });
    if (itValidNotAfter != certProps.end())
    {
        if (const auto* value = std::get_if<uint64_t>(&itValidNotAfter->second))
        {
            certData.notAfter = *value;
        }
    }

    auto itValidNotBefore =
        std::ranges::find_if(certProps, [](const auto& property) {
            return property.first == "ValidNotBefore";
        });
    if (itValidNotBefore != certProps.end())
    {
        if (const auto* value =
                std::get_if<uint64_t>(&itValidNotBefore->second))
        {
            certData.notBefore = *value;
        }
    }

    constructCertificateResponse(asyncResp, chassisID, componentID,
                                 certificateID, certPath, spdmService,
                                 certData);
}

/**
 * @brief Retrieves certificate information for a trusted component
 *
 * This function retrieves the certificate details for a specific trusted
 * component, including the certificate string, key usage, issuer, subject, and
 * validity dates. It makes D-Bus calls to fetch both certificate and SPDM
 * responder properties.
 *
 * @param req The HTTP request object
 * @param asyncResp The asynchronous response object to populate with
 * certificate data
 * @param componentID The ID of the trusted component
 * @param chassisID The ID of the chassis containing the component
 * @param certificateID The ID of the certificate to retrieve
 */
inline void getTrustedComponentCertificate(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& componentID, const std::string& endpointComponent,
    const std::string& chassisID, const std::string& certificateID)
{
    std::string certPath = "/xyz/openbmc_project/SPDM/";
    certPath.append(endpointComponent);
    constexpr std::array<std::string_view, 1> interfaces = {
        "xyz.openbmc_project.SPDM.Responder"};
    dbus::utility::getDbusObject(
        certPath, interfaces,
        [asyncResp, chassisID, componentID, certificateID,
         certPath](const boost::system::error_code& mapperEc,
                   const dbus::utility::MapperGetObject& services) {
            if (mapperEc || services.empty())
            {
                BMCWEB_LOG_ERROR("Unable to resolve SPDM service for {}: {}",
                                 certPath, mapperEc);
                messages::internalError(asyncResp->res);
                return;
            }

            const std::string& spdmService = services.front().first;
            CertificateData certData;
            dbus::utility::getAllProperties(
                spdmService, certPath, "xyz.openbmc_project.Certs.Certificate",
                [asyncResp, chassisID, componentID, certificateID, certPath,
                 spdmService, certData](
                    const boost::system::error_code& ec,
                    const dbus::utility::DBusPropertiesMap& certProps) mutable {
                    handleCertificateProperties(
                        asyncResp, chassisID, componentID, certificateID,
                        certPath, spdmService, ec, certProps, certData);
                });
        });
}

/**
 * @brief Common function to check if a component is enabled and matches
 * endpoint
 * @param asyncResp Response object
 * @param subtree Subtree containing paths and services to check
 * @param endpoint Endpoint to validate against
 * @param callback Function to call if component is enabled and matches
 * @param isCollection Flag to indicate if this is a collection request
 */
inline void isComponentEnabled(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const dbus::utility::GetSubTreeType& subtree, const std::string& endpoint,
    const bool& isCollection, const std::function<void()>& callback)

{
    if (subtree.empty())
    {
        BMCWEB_LOG_ERROR("Empty subtree provided");
        messages::resourceNotFound(asyncResp->res, "TrustedComponent",
                                   trusted_component_utils::componentId(
                                       endpoint, device_prefix::prefix()));
        return;
    }

    const std::string& endpointComponent =
        std::filesystem::path(endpoint).filename().string();
    BMCWEB_LOG_DEBUG("endpointComponent: {}", endpointComponent);
    if (endpointComponent.empty())
    {
        BMCWEB_LOG_ERROR("Invalid endpoint format: {}", endpoint);
        return;
    }
    for (const auto& [path, services] : subtree)
    {
        if (services.empty())
        {
            continue;
        }

        std::string pathComponent =
            std::filesystem::path(path).filename().string();
        if (pathComponent.empty())
        {
            BMCWEB_LOG_ERROR("Invalid path format: {}", path);
            continue;
        }

        if (pathComponent != endpointComponent)
        {
            continue;
        }

        // For collections, we don't need to check if the component is enabled
        if (isCollection)
        {
            callback();
            return;
        }

        dbus::utility::getProperty<bool>(
            services[0].first, path, "xyz.openbmc_project.Object.Enable",
            "Enabled",
            [asyncResp, endpointComponent, callback](
                const boost::system::error_code& ec, const bool& enabled) {
                if (ec)
                {
                    BMCWEB_LOG_ERROR("Error reading Enabled property: {}", ec);
                    messages::internalError(asyncResp->res);
                    return;
                }
                if (!enabled)
                {
                    messages::resourceNotFound(
                        asyncResp->res, "TrustedComponent", endpointComponent);
                    return;
                }
                callback();
            });
        return;
    }
    messages::resourceNotFound(asyncResp->res, "TrustedComponent",
                               trusted_component_utils::componentId(
                                   endpoint, device_prefix::prefix()));
}

/**
 * @brief POST to the certificate collection of a trusted component.
 * Only TPM certificates are installable; SPDM certificates are read from the
 * device.
 */
inline void handleTrustedComponentCertificatesCollectionPost(
    crow::App& app, const crow::Request& req,
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisID, const std::string& componentID)
{
    if (!redfish::setUpRedfishRoute(app, req, asyncResp))
    {
        return;
    }

    // Parse the body now, while the request is in scope, but report a bad
    // body only for a TPM: SPDM certificates return 405 for any body. Same
    // body format as getCertificateFromReqBody, whose extra internalError
    // would turn a client error into a 500.
    crow::Response parseResponse;
    std::string certificate;
    nlohmann::json reqJson;
    if (parseRequestAsJson(req, reqJson) != JsonParseResult::Success)
    {
        // Not JSON: the body is the PEM certificate.
        certificate = req.body();
    }
    else
    {
        std::optional<std::string> certificateType;
        if (!json_util::readJsonPatch(req, parseResponse, "CertificateString",
                                      certificate, "CertificateType",
                                      certificateType))
        {
            certificate.clear();
        }
        else if (certificateType && *certificateType != "PEM")
        {
            messages::propertyValueNotInList(parseResponse, *certificateType,
                                             "CertificateType");
            certificate.clear();
        }
    }
    const boost::beast::http::status parseStatus = parseResponse.result();
    nlohmann::json parseError = parseResponse.jsonValue;

    getChassisAssociatedEndpoint(
        chassisID,
        [asyncResp, chassisID, componentID, certificate, parseStatus,
         parseError](const std::string& /*endpoint*/, bool exists,
                     const std::optional<std::string>& chassisPath) {
            if (!chassisPath)
            {
                messages::resourceNotFound(asyncResp->res, "Chassis",
                                           chassisID);
                return;
            }
            if (exists)
            {
                // SPDM certificates are read from the device: 405 for any
                // body, as before TPM support.
                asyncResp->res.setHeader(boost::beast::http::field::allow,
                                         "GET");
                messages::operationNotAllowed(asyncResp->res);
                return;
            }
            if (certificate.empty())
            {
                if (parseStatus != boost::beast::http::status::ok)
                {
                    asyncResp->res.result(parseStatus);
                    asyncResp->res.jsonValue = parseError;
                    return;
                }
                messages::unrecognizedRequestBody(asyncResp->res);
                return;
            }
            nvidia::handleTpmCertificatePost(asyncResp, chassisID, componentID,
                                             certificate, *chassisPath);
        },
        std::nullopt, componentID);
}

/**
 * @brief DELETE of a trusted component certificate. Only TPM certificates
 * are deletable.
 */
inline void handleTrustedComponentCertificateDelete(
    crow::App& app, const crow::Request& req,
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisID, const std::string& componentID,
    const std::string& certificateID)
{
    if (!redfish::setUpRedfishRoute(app, req, asyncResp))
    {
        return;
    }

    getChassisAssociatedEndpoint(
        chassisID,
        [asyncResp, chassisID, componentID,
         certificateID](const std::string& /*endpoint*/, bool exists,
                        const std::optional<std::string>& chassisPath) {
            if (!chassisPath)
            {
                messages::resourceNotFound(asyncResp->res, "Chassis",
                                           chassisID);
                return;
            }
            if (exists)
            {
                asyncResp->res.setHeader(boost::beast::http::field::allow,
                                         "GET");
                messages::resourceCannotBeDeleted(asyncResp->res);
                return;
            }
            nvidia::handleTpmCertificateDelete(asyncResp, componentID,
                                               certificateID, *chassisPath);
        },
        std::nullopt, componentID);
}

/**
 * @brief Handles GET request for a trusted component's certificate
 *
 * This function processes requests to retrieve certificate information for a
 * specific trusted component. It validates the chassis and component IDs,
 * checks if the component is enabled, and retrieves the certificate details if
 * found.
 *
 * @param app The Crow application instance
 * @param req The HTTP request object
 * @param asyncResp The asynchronous response object
 * @param chassisID The ID of the chassis containing the component
 * @param componentID The ID of the trusted component
 * @param certificateID The ID of the certificate to retrieve (must be
 * "CertChain")
 */
inline void handleTrustedComponentCertificateGet(
    crow::App& app, const crow::Request& req,
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisID, const std::string& componentID,
    const std::string& certificateID)
{
    const bool& isCollection = false;
    if (!redfish::setUpRedfishRoute(app, req, asyncResp))
    {
        return;
    }

    getChassisAssociatedEndpoint(
        chassisID,
        [asyncResp, chassisID, componentID, certificateID,
         isCollection](const std::string& endpoint, bool exists,
                       const std::optional<std::string>& chassisPath) {
            if (!chassisPath)
            {
                messages::resourceNotFound(asyncResp->res, "Chassis",
                                           chassisID);
                return;
            }
            if (!exists)
            {
                nvidia::handleTpmCertificateGet(asyncResp, chassisID,
                                                componentID, certificateID,
                                                *chassisPath);
                return;
            }
            asyncResp->res.setHeader(boost::beast::http::field::allow, "GET");
            if (certificateID != "CertChain")
            {
                BMCWEB_LOG_DEBUG("Not a valid Certificate ID");
                messages::resourceNotFound(asyncResp->res, "Certificate",
                                           certificateID);
                return;
            }
            if (!validateComponentID(componentID, endpoint, asyncResp))
            {
                return;
            }

            const std::array<std::string_view, 1> interfaces = {
                "xyz.openbmc_project.SPDM.Responder"};

            dbus::utility::getSubTree(
                "/xyz/openbmc_project/SPDM", 0, interfaces,
                [asyncResp, chassisID, componentID, certificateID, endpoint,
                 isCollection](
                    const boost::system::error_code& ec,
                    const dbus::utility::MapperGetSubTreeResponse& subtree) {
                    if (ec)
                    {
                        BMCWEB_LOG_ERROR("GetSubTree error: {}", ec);
                        messages::internalError(asyncResp->res);
                        return;
                    }

                    isComponentEnabled(
                        asyncResp, subtree, endpoint, isCollection,
                        [asyncResp, chassisID, componentID, certificateID,
                         endpoint] {
                            std::string endpointComponent =
                                std::filesystem::path(endpoint)
                                    .filename()
                                    .string();
                            getTrustedComponentCertificate(
                                asyncResp, componentID, endpointComponent,
                                chassisID, certificateID);
                        });
                });
        },
        std::nullopt, componentID);
}

/**
 * @brief Handles collection of certificates for a trusted component
 * @param app Crow app
 * @param req HTTP request
 * @param asyncResp Response object
 * @param chassisID ID of the chassis containing trusted components
 * @param componentID ID of the trusted component
 */
inline void handleTrustedComponentCertificatesCollectionGet(
    crow::App& app, const crow::Request& req,
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisID, const std::string& componentID)
{
    if (!redfish::setUpRedfishRoute(app, req, asyncResp))
    {
        return;
    }

    getChassisAssociatedEndpoint(
        chassisID,
        [asyncResp, chassisID,
         componentID](const std::string& endpoint, bool exists,
                      const std::optional<std::string>& chassisPath) {
            if (!chassisPath)
            {
                messages::resourceNotFound(asyncResp->res, "Chassis",
                                           chassisID);
                return;
            }
            if (!exists)
            {
                nvidia::handleTpmCertificatesCollectionGet(
                    asyncResp, chassisID, componentID, *chassisPath);
                return;
            }
            asyncResp->res.setHeader(boost::beast::http::field::allow, "GET");
            if (!validateComponentID(componentID, endpoint, asyncResp))
            {
                return;
            }

            const std::array<std::string_view, 1> interfaces = {
                "xyz.openbmc_project.SPDM.Responder"};

            dbus::utility::getSubTree(
                "/xyz/openbmc_project/SPDM", 0, interfaces,
                [asyncResp, chassisID, componentID, endpoint](
                    const boost::system::error_code& ec,
                    const dbus::utility::MapperGetSubTreeResponse& subtree) {
                    if (ec)
                    {
                        BMCWEB_LOG_ERROR("GetSubTree error: {}", ec);
                        messages::internalError(asyncResp->res);
                        return;
                    }

                    isComponentEnabled(
                        asyncResp, subtree, endpoint, true,
                        [asyncResp, chassisID, componentID] {
                            std::string url = "/redfish/v1/Chassis/";
                            url += chassisID;
                            url += "/TrustedComponents/";
                            url += componentID;
                            url += "/Certificates";
                            asyncResp->res.jsonValue = {
                                {"@odata.id", url},
                                {"@odata.type",
                                 "#CertificateCollection.CertificateCollection"},
                                {"Name", "Chassis Certificate Collection"},
                                {"Description",
                                 "A Collection of Certificate instances"}};

                            nlohmann::json& members =
                                asyncResp->res.jsonValue["Members"];
                            members = nlohmann::json::array();
                            members.push_back(
                                {{"@odata.id", url + "/CertChain"}});

                            asyncResp->res.jsonValue["Members@odata.count"] =
                                members.size();
                        });
                });
        },
        std::nullopt, componentID);
}

/**
 * @brief Handles GET requests for a specific TrustedComponent
 * @param app Crow app
 * @param req HTTP request
 * @param asyncResp Response object
 * @param chassisID ID of the chassis
 * @param componentID ID of the component to retrieve
 */
inline void handleTrustedComponentGet(
    crow::App& app, const crow::Request& req,
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisID, const std::string& componentID)
{
    const bool& isCollection = false;
    if (!redfish::setUpRedfishRoute(app, req, asyncResp))
    {
        return;
    }

    getChassisAssociatedEndpoint(
        chassisID,
        [asyncResp, chassisID, componentID,
         isCollection](const std::string& endpoint, bool exists,
                       const std::optional<std::string>& chassisPath) {
            if (!chassisPath)
            {
                messages::resourceNotFound(asyncResp->res, "Chassis",
                                           chassisID);
                return;
            }
            if (!exists)
            {
                handleTpmComponentGet(asyncResp, chassisID, componentID,
                                      endpoint);
                return;
            }
            if (!validateComponentID(componentID, endpoint, asyncResp))
            {
                return;
            }

            const std::array<std::string_view, 1> interfaces = {
                "xyz.openbmc_project.SPDM.Responder"};

            dbus::utility::getSubTree(
                "/xyz/openbmc_project/SPDM", 0, interfaces,
                [asyncResp, chassisID, componentID, endpoint, isCollection](
                    const boost::system::error_code& ec,
                    const dbus::utility::MapperGetSubTreeResponse& subtree) {
                    if (ec)
                    {
                        BMCWEB_LOG_ERROR(
                            "GetSubTree for SPDM objects failed: {}", ec);
                        messages::internalError(asyncResp->res);
                        return;
                    }

                    isComponentEnabled(
                        asyncResp, subtree, endpoint, isCollection,
                        [asyncResp, chassisID, componentID, endpoint, subtree] {
                            for (const auto& [path, services] : subtree)
                            {
                                if (services.empty())
                                {
                                    continue;
                                }
                                std::string endpointComponent =
                                    std::filesystem::path(endpoint)
                                        .filename()
                                        .string();

                                if (std::filesystem::path(path)
                                        .filename()
                                        .string() != endpointComponent)
                                {
                                    continue;
                                }

                                finalizeTrustedComponent(
                                    asyncResp, chassisID, componentID,
                                    endpointComponent, services);
                                return;
                            }
                            messages::resourceNotFound(asyncResp->res,
                                                       "TrustedComponent",
                                                       componentID);
                        });
                });
        },
        std::nullopt, componentID);
}

/**
 * @brief Registers REST routes for TrustedComponents
 * @param app Crow app to register routes on
 */
inline void requestRoutesTrustedComponents(App& app)
{
    BMCWEB_ROUTE(app, "/redfish/v1/Chassis/<str>/TrustedComponents/")
        .privileges(redfish::privileges::privilegeSetLogin)
        .methods(boost::beast::http::verb::get)(std::bind_front(
            handleTrustedComponentsCollectionGet, std::ref(app)));

    BMCWEB_ROUTE(app, "/redfish/v1/Chassis/<str>/TrustedComponents/<str>/")
        .privileges(redfish::privileges::privilegeSetLogin)
        .methods(boost::beast::http::verb::get)(
            std::bind_front(handleTrustedComponentGet, std::ref(app)));

    BMCWEB_ROUTE(
        app,
        "/redfish/v1/Chassis/<str>/TrustedComponents/<str>/Certificates/<str>/")
        .privileges(redfish::privileges::getCertificate)
        .methods(boost::beast::http::verb::get)(std::bind_front(
            handleTrustedComponentCertificateGet, std::ref(app)));

    BMCWEB_ROUTE(
        app, "/redfish/v1/Chassis/<str>/TrustedComponents/<str>/Certificates/")
        .privileges(redfish::privileges::getCertificateCollection)
        .methods(boost::beast::http::verb::get)(std::bind_front(
            handleTrustedComponentCertificatesCollectionGet, std::ref(app)));

    BMCWEB_ROUTE(
        app, "/redfish/v1/Chassis/<str>/TrustedComponents/<str>/Certificates/")
        .privileges(redfish::privileges::postCertificateCollection)
        .methods(boost::beast::http::verb::post)(std::bind_front(
            handleTrustedComponentCertificatesCollectionPost, std::ref(app)));

    BMCWEB_ROUTE(
        app,
        "/redfish/v1/Chassis/<str>/TrustedComponents/<str>/Certificates/<str>/")
        .privileges(redfish::privileges::deleteCertificate)
        .methods(boost::beast::http::verb::delete_)(std::bind_front(
            handleTrustedComponentCertificateDelete, std::ref(app)));
}

} // namespace redfish
