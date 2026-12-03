/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION &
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
#include "dbus_utility.hpp"
#include "error_messages.hpp"
#include "http_request.hpp"
#include "logging.hpp"
#include "nvidia_messages.hpp"
#include "query.hpp"
#include "registries/privilege_registry.hpp"
#include "utils/json_utils.hpp"

#include <systemd/sd-bus.h>

#include <boost/system/error_code.hpp>
#include <sdbusplus/message.hpp>

#include <array>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace redfish
{
namespace nvidia_oem_chassis_recovery
{

/**
 * Maps a SetRecoveryMode D-Bus error to the response. ResourceNotFound: the
 * chassis is on and the GPU recovery controller did not answer OCP force
 * recovery; power off and retry.
 */
inline void handleSetRecoveryModeError(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisId, std::string_view errorName)
{
    if (errorName == "xyz.openbmc_project.Common.Error.ResourceNotFound")
    {
        messages::forceRecoveryPowerOffRequired(asyncResp->res, chassisId);
        return;
    }
    BMCWEB_LOG_ERROR("SetRecoveryMode for {} failed: {}", chassisId, errorName);
    messages::internalError(asyncResp->res);
}

/**
 * Responds to a successful SetRecoveryMode with the next step for the client,
 * from the chassis power state read after the call (the current state, not
 * the one the service saw): Off means power on to continue the recovery (the
 * service asserts the GPU recovery line when the chassis is off); anything
 * else is Base Success (the device was put into recovery mode now).
 */
inline void handleSetRecoveryModeSuccess(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisId, const boost::system::error_code& ec,
    std::string_view powerState)
{
    if (ec)
    {
        BMCWEB_LOG_WARNING(
            "SetRecoveryMode for {} succeeded; chassis power state unknown: {}",
            chassisId, ec.message());
    }
    else if (powerState == "xyz.openbmc_project.State.Chassis.PowerState.Off")
    {
        messages::forceRecoveryPowerOnRequired(asyncResp->res, chassisId);
        return;
    }
    messages::success(asyncResp->res);
}

/**
 * Reads the current power state of the first chassis state object, the one
 * the recovery service follows, and responds to a successful SetRecoveryMode.
 */
inline void afterSetRecoveryMode(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisId)
{
    constexpr std::array<std::string_view, 1> interfaces{
        "xyz.openbmc_project.State.Chassis"};
    dbus::utility::getSubTree(
        "/xyz/openbmc_project/state", 0, interfaces,
        [asyncResp,
         chassisId](const boost::system::error_code& ec,
                    const dbus::utility::MapperGetSubTreeResponse& subtree) {
            if (ec || subtree.empty() || subtree.front().second.empty())
            {
                BMCWEB_LOG_WARNING(
                    "SetRecoveryMode for {} succeeded; no chassis state object",
                    chassisId);
                messages::success(asyncResp->res);
                return;
            }
            dbus::utility::getProperty<std::string>(
                subtree.front().second.front().first, subtree.front().first,
                "xyz.openbmc_project.State.Chassis", "CurrentPowerState",
                [asyncResp, chassisId](const boost::system::error_code& ec2,
                                       const std::string& powerState) {
                    handleSetRecoveryModeSuccess(asyncResp, chassisId, ec2,
                                                 powerState);
                });
        });
}

/** Returns the D-Bus error name of a failed method reply, or "". */
inline std::string_view dbusErrorName(const sdbusplus::message_t& msg)
{
    const sd_bus_error* error = msg.get_error();
    if (error == nullptr || error->name == nullptr)
    {
        return {};
    }
    return error->name;
}

inline void afterSetRecoveryModeInterfacesFound(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisId, const boost::system::error_code& ec,
    const dbus::utility::MapperGetSubTreeResponse& paths)
{
    if (ec)
    {
        BMCWEB_LOG_ERROR("getSubTree failed for chassisId {}: {}", chassisId,
                         ec.message());
        messages::internalError(asyncResp->res);
        return;
    }

    if (paths.empty())
    {
        messages::resourceNotFound(asyncResp->res, "Action",
                                   "NvidiaChassis.SetRecoveryMode");
        return;
    }

    int objPathCount = 0;
    std::string objectPath;
    std::string service;
    for (const auto& [path, serviceMap] : paths)
    {
        if (std::filesystem::path(path).filename() == chassisId)
        {
            objPathCount++;
            objectPath = path;
            service = serviceMap.front().first;
        }
    }

    if (objectPath.empty())
    {
        messages::resourceNotFound(asyncResp->res, "Chassis", chassisId);
        return;
    }

    if (objPathCount > 1)
    {
        BMCWEB_LOG_ERROR(
            "Multiple SetRecoveryMode interface object paths ({}) found for chassisId: {}",
            objPathCount, chassisId);
        messages::internalError(asyncResp->res);
        return;
    }

    sdbusplus::message::object_path path(objectPath);
    dbus::utility::async_method_call(
        [asyncResp, chassisId](const boost::system::error_code& ec2,
                               const sdbusplus::message_t& msg) {
            if (ec2)
            {
                handleSetRecoveryModeError(asyncResp, chassisId,
                                           dbusErrorName(msg));
                return;
            }
            afterSetRecoveryMode(asyncResp, chassisId);
        },
        service, path, "com.nvidia.SetRecoveryMode", "SetRecoveryMode");
}

inline void handleChassisOemNvidiaSetRecoveryMode(
    crow::App& app, const crow::Request& req,
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisId)
{
    if (!redfish::setUpRedfishRoute(app, req, asyncResp))
    {
        return;
    }

    // SetRecoveryMode accepts only empty body or empty JSON object {}; fail if
    // any parameters or other JSON is given.
    if (!json_util::requireEmptyOrEmptyJsonObject(
            asyncResp->res, req.body(), "NvidiaChassis.SetRecoveryMode"))
    {
        return;
    }

    std::array<std::string_view, 1> interfaces{"com.nvidia.SetRecoveryMode"};
    dbus::utility::getSubTree(
        "/xyz/openbmc_project/inventory", 0, interfaces,
        std::bind_front(afterSetRecoveryModeInterfacesFound, asyncResp,
                        chassisId));
}

} // namespace nvidia_oem_chassis_recovery

/**
 * ChassisRecoveryActions derived class for delivering Chassis
 */
inline void requestRoutesChassisOemNvidiaRecoveryActions(App& app)
{
    BMCWEB_ROUTE(
        app,
        "/redfish/v1/Chassis/<str>/Actions/Oem/NvidiaChassis.SetRecoveryMode/")
        .privileges(redfish::privileges::postComputerSystem)
        .methods(boost::beast::http::verb::post)(std::bind_front(
            nvidia_oem_chassis_recovery::handleChassisOemNvidiaSetRecoveryMode,
            std::ref(app)));
}

} // namespace redfish
