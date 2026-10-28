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
#include "app.hpp"
#include "async_resp.hpp"
#include "error_messages.hpp"
#include "http_request.hpp"
#include "query.hpp"
#include "registries/privilege_registry.hpp"
#include "str_utility.hpp"
#include "utils/chassis_utils.hpp"
#include "utils/nvidia_processor_utils.hpp"

#include <boost/beast/http/field.hpp>
#include <boost/beast/http/verb.hpp>
#include <boost/url/format.hpp>
#include <utils/dbus_utils.hpp>
#include <utils/environment_util.hpp>
#include <utils/json_utils.hpp>
#include <utils/processor_utils.hpp>

#include <algorithm>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>

namespace redfish
{
// Map of service name to list of interfaces
using MapperServiceMap =
    std::vector<std::pair<std::string, std::vector<std::string>>>;

// PATCH handler of a GPU EnvironmentMetrics resource.
inline void handleProcessorEnvironmentMetricsPatch(
    App& app, const crow::Request& req,
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& systemName, const std::string& processorId)
{
    if (!redfish::setUpRedfishRoute(app, req, asyncResp))
    {
        return;
    }
    if (systemName != BMCWEB_REDFISH_SYSTEM_URI_NAME)
    {
        messages::resourceNotFound(asyncResp->res, "ComputerSystem",
                                   systemName);
        return;
    }
    redfish::nvidia_processor_utils::EnvironmentMetricsPatch patch;
    if (!redfish::nvidia_processor_utils::readEnvironmentMetricsPatch(
            req, asyncResp->res, patch))
    {
        return;
    }
    if constexpr (BMCWEB_NVIDIA_OEM_PROPERTIES)
    {
        // update Edpp Setpoint
        if (patch.edppSetPoint)
        {
            redfish::processor_utils::getProcessorObject(
                asyncResp, processorId,
                std::bind_front(
                    redfish::nvidia_env_utils::handleProcessorEdppObject,
                    *patch.edppSetPoint,
                    patch.edppPersistency.value_or(false)));
        }
        if (patch.basePowerWattsSetPoint)
        {
            redfish::nvidia_env_utils::patchBasePowerWatts(
                asyncResp, processorId, *patch.basePowerWattsSetPoint,
                patch.basePowerWattsPersistency.value_or(false));
        }
    }

    // Update power limit
    if (patch.powerLimitSetPoint)
    {
        const int setPoint = *patch.powerLimitSetPoint;
        const std::array<std::string_view, 2> interfacesList = {
            "xyz.openbmc_project.Inventory.Item.Cpu",
            "xyz.openbmc_project.Inventory.Item.Accelerator"};

        const bool persistency = patch.powerLimitPersistency.value_or(false);

        dbus::utility::getSubTree(
            "/xyz/openbmc_project/inventory", 0, interfacesList,
            std::bind_front(
                redfish::nvidia_env_utils::handleProcessorPowerLimitSubtree,
                asyncResp, processorId, setPoint, persistency));
    }
}

inline void requestRoutesProcessorEnvironmentMetrics(App& app)
{
    BMCWEB_ROUTE(
        app, "/redfish/v1/Systems/<str>/Processors/<str>/EnvironmentMetrics/")
        .privileges(redfish::privileges::getProcessor)
        .methods(boost::beast::http::verb::get)(
            [&app](const crow::Request& req,
                   const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
                   const std::string& systemName,
                   const std::string& processorId) {
                if (!redfish::setUpRedfishRoute(app, req, asyncResp))
                {
                    return;
                }
                if (systemName != BMCWEB_REDFISH_SYSTEM_URI_NAME)
                {
                    messages::resourceNotFound(asyncResp->res, "ComputerSystem",
                                               systemName);
                    return;
                }
                std::string envMetricsURI =
                    "/redfish/v1/Systems/" +
                    std::string(BMCWEB_REDFISH_SYSTEM_URI_NAME) +
                    "/Processors/";
                envMetricsURI += processorId;
                envMetricsURI += "/EnvironmentMetrics";
                asyncResp->res.jsonValue["@odata.type"] =
                    "#EnvironmentMetrics.v1_3_0.EnvironmentMetrics";
                asyncResp->res.jsonValue["@odata.id"] = envMetricsURI;
                asyncResp->res.jsonValue["Id"] = "Environment Metrics";
                asyncResp->res.jsonValue["Name"] =
                    processorId + " Environment Metrics";

                redfish::nvidia_env_utils::getProcessorEnvironmentMetricsData(
                    asyncResp, processorId);
            });

    BMCWEB_ROUTE(
        app, "/redfish/v1/Systems/<str>/Processors/<str>/EnvironmentMetrics/")
        .privileges(redfish::privileges::patchProcessor)
        .methods(boost::beast::http::verb::patch)(std::bind_front(
            handleProcessorEnvironmentMetricsPatch, std::ref(app)));
}

inline void requestRoutesEdppReset(App& app)
{
    /**
     * Functions triggers appropriate requests on DBus
     */
    BMCWEB_ROUTE(
        app,
        "/redfish/v1/Systems/<str>/Processors/<str>/EnvironmentMetrics/Actions/Oem/NvidiaEnvironmentMetrics.ResetEDPp/")
        .privileges({{"Login"}})
        .methods(boost::beast::http::verb::post)(
            [&app](const crow::Request& req,
                   const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
                   const std::string& systemName,
                   const std::string& processorId) {
                if (!redfish::setUpRedfishRoute(app, req, asyncResp))
                {
                    return;
                }
                if (systemName != BMCWEB_REDFISH_SYSTEM_URI_NAME)
                {
                    messages::resourceNotFound(asyncResp->res, "ComputerSystem",
                                               systemName);
                    return;
                }
                redfish::processor_utils::getProcessorObject(
                    asyncResp, processorId,
                    [](const std::shared_ptr<bmcweb::AsyncResp>&
                           lambdaAsyncResp,
                       const std::string& lambdaProcessorId,
                       const std::string& objectPath,
                       const MapperServiceMap& serviceMap,
                       [[maybe_unused]] const std::string& deviceType) {
                        redfish::nvidia_env_utils::postEdppReset(
                            lambdaAsyncResp, lambdaProcessorId, objectPath,
                            serviceMap);
                    });
            });
}

inline void requestRoutesProcessorEnvironmentMetricsClearOOBSetPoint(App& app)
{
    BMCWEB_ROUTE(
        app,
        "/redfish/v1/Systems/<str>/Processors/<str>/"
        "EnvironmentMetrics/Actions/Oem/NvidiaEnvironmentMetrics.ClearOOBSetPoint/")

        .privileges({{"ConfigureComponents"}})
        .methods(boost::beast::http::verb::post)(
            [&app](const crow::Request& req,
                   const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
                   const std::string& systemName,
                   const std::string& processorId) {
                if (!redfish::setUpRedfishRoute(app, req, asyncResp))
                {
                    return;
                }
                if (systemName != BMCWEB_REDFISH_SYSTEM_URI_NAME)
                {
                    messages::resourceNotFound(asyncResp->res, "ComputerSystem",
                                               systemName);
                    return;
                }

                const std::array<std::string_view, 1> interfaces = {
                    "com.nvidia.Common.ClearPowerCap"};

                dbus::utility::getSubTree(
                    "/xyz/openbmc_project/inventory", 0, interfaces,
                    [asyncResp, processorId](
                        const boost::system::error_code& ec,
                        const dbus::utility::GetSubTreeType& subtree) {
                        if (ec)
                        {
                            messages::internalError(asyncResp->res);
                            return;
                        }

                        // Iterate over all retrieved ObjectPaths.
                        for (const std::pair<
                                 std::string,
                                 std::vector<std::pair<
                                     std::string, std::vector<std::string>>>>&
                                 object : subtree)
                        {
                            const std::string& path = object.first;
                            const std::vector<std::pair<
                                std::string, std::vector<std::string>>>&
                                connectionNames = object.second;

                            sdbusplus::object_path objPath(path);
                            if (objPath.filename() != processorId)
                            {
                                continue;
                            }

                            if (connectionNames.empty())
                            {
                                BMCWEB_LOG_ERROR("Got 0 Connection names");
                                continue;
                            }

                            const std::string& connectionName =
                                connectionNames[0].first;
                            const std::vector<std::string>& lambdaInterfaces =
                                connectionNames[0].second;

                            if (std::ranges::find(
                                    lambdaInterfaces,

                                    "com.nvidia.Common.ClearPowerCap") !=
                                lambdaInterfaces.end())
                            {
                                redfish::chassis_utils::resetPowerLimit(
                                    asyncResp, objPath, connectionName);
                            }

                            return;
                        }

                        messages::resourceNotFound(
                            asyncResp->res, "#Processor.v1_20_0.Processor",
                            processorId);
                    });
            });
}

} // namespace redfish
