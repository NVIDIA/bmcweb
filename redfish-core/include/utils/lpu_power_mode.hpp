// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES.
#pragma once

#include "async_resp.hpp"
#include "dbus_utility.hpp"
#include "error_messages.hpp"
#include "http_request.hpp"
#include "logging.hpp"
#include "utils/json_utils.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace redfish::lpu_power_mode
{
inline constexpr std::string_view chassisId = "HGX_Chassis_0";
inline constexpr std::string_view controlId = "TotalLPU_Power_0";
inline constexpr std::string_view path =
    "/xyz/openbmc_project/control/power/TotalLPU_Power_0";
inline constexpr std::string_view interface = "com.nvidia.LPUPowerMode";
inline constexpr std::string_view uri =
    "/redfish/v1/Chassis/HGX_Chassis_0/Controls/TotalLPU_Power_0";
// The power sensor this control limits, reported as the Sensor excerpt.
inline constexpr std::string_view sensorPath =
    "/xyz/openbmc_project/sensors/power/HGX_Chassis_0_TotalLPU_Power_0";
inline constexpr std::string_view sensorUri =
    "/redfish/v1/Chassis/HGX_Chassis_0/Sensors/HGX_Chassis_0_TotalLPU_Power_0";
inline constexpr std::string_view maxQProfile = "MaxQ";
inline constexpr std::string_view maxPProfile = "MaxP";
inline constexpr std::array<std::string_view, 2> supportedPowerModes = {
    maxQProfile, maxPProfile};
using PowerProfile = std::tuple<std::string, uint32_t, std::string>;
using PowerProfiles = std::vector<PowerProfile>;
using ProfileSnapshot = std::tuple<std::string, PowerProfiles, std::string>;
using ServiceCallback = std::function<void(const std::string&)>;

inline bool isSupportedPowerMode(std::string_view mode)
{
    return std::ranges::find(supportedPowerModes, mode) !=
           supportedPowerModes.end();
}

inline bool validProfiles(const PowerProfiles& profiles,
                          const std::string& status)
{
    if (status == "Unavailable")
    {
        return profiles.empty();
    }
    if ((status != "Tentative" && status != "Final") || profiles.size() != 2)
    {
        return false;
    }
    const auto& [qName, qWatts, qDescription] = profiles[0];
    const auto& [pName, pWatts, pDescription] = profiles[1];
    return qName == maxQProfile && pName == maxPProfile && qWatts > 0 &&
           pWatts > qWatts && !qDescription.empty() && !pDescription.empty();
}

inline bool matches(std::string_view chassis, std::string_view control)
{
    return chassis == chassisId && control == controlId;
}

// Keep this mapping local to the LPU control. Other platforms' generic
// ControlMode/PowerMode mappings have different semantics.
inline void populate(nlohmann::json& json, const std::string& mode,
                     const PowerProfiles& profiles = {})
{
    json["@odata.type"] = "#Control.v1_3_0.Control";
    json["@odata.id"] = uri;
    json["Id"] = controlId;
    json["Name"] = "System Power Control";
    json["ControlType"] = "Power";
    // The approved LP30 Redfish contract defines ControlMode as the fixed,
    // read-only Automatic value. D-Bus backs only the MaxQ/MaxP selector.
    json["ControlMode"] = "Automatic";
    json["PhysicalContext"] = "Accelerator";
    json["SetPointUnits"] = "W";
    json["SetPoint"] = nullptr;
    auto& nvidia = json["Oem"]["Nvidia"];
    nvidia["@odata.type"] = "#NvidiaControl.v1_0_0.NvidiaControl";
    nvidia["PowerMode@Redfish.AllowableValues"] = supportedPowerModes;
    nvidia["PowerMode"] = nullptr;
    nvidia["PowerModeProfiles"] = nlohmann::json::array();
    for (const auto& [name, watts, description] : profiles)
    {
        nvidia["PowerModeProfiles"].push_back({{"PowerMode", name},
                                               {"MaxPowerWatts", watts},
                                               {"Description", description}});
        if (name == mode)
        {
            json["SetPoint"] = watts;
        }
    }
    json["Status"] = {{"Health", "Warning"}, {"State", "UnavailableOffline"}};
    if (isSupportedPowerMode(mode))
    {
        nvidia["PowerMode"] = mode;
        json["Status"] = {{"Health", "OK"}, {"State", "Enabled"}};
    }
    auto& related = json["RelatedItem"];
    related = nlohmann::json::array();
    for (size_t index = 0; index < 16; ++index)
    {
        related.push_back(
            {{"@odata.id",
              "/redfish/v1/Systems/HGX_Baseboard_0/Processors/LPU_" +
                  std::to_string(index)}});
    }
}

inline bool readPatch(nlohmann::json& input, crow::Response& response,
                      std::optional<std::string>& powerMode)
{
    std::optional<nlohmann::json> oem;
    std::optional<nlohmann::json> setPoint;
    std::optional<nlohmann::json> controlMode;
    if (!json_util::readJson(input, response, "Oem", oem, "SetPoint", setPoint,
                             "ControlMode", controlMode))
    {
        return false;
    }
    // Validate the entire request before calling the backend. A mixed PATCH
    // must not change the mode and then fail on an unsupported watt setpoint.
    if (setPoint)
    {
        messages::propertyNotWritable(response, "SetPoint");
        return false;
    }
    if (controlMode)
    {
        messages::propertyNotWritable(response, "ControlMode");
        return false;
    }
    if (!oem)
    {
        messages::emptyJSON(response);
        return false;
    }
    nlohmann::json nvidia;
    if (!json_util::readJson(*oem, response, "Nvidia", nvidia) ||
        !json_util::readJson(nvidia, response, "PowerMode", powerMode))
    {
        return false;
    }
    if (!powerMode)
    {
        messages::propertyMissing(response, "Oem/Nvidia/PowerMode");
        return false;
    }
    if (!isSupportedPowerMode(*powerMode))
    {
        messages::propertyValueNotInList(response, *powerMode,
                                         "Oem/Nvidia/PowerMode");
        return false;
    }
    return true;
}

inline void afterGetServiceObject(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const ServiceCallback& callback, const boost::system::error_code& ec,
    const dbus::utility::MapperGetObject& object)
{
    if (ec || object.empty())
    {
        messages::resourceNotFound(asyncResp->res, "Control", controlId);
        return;
    }
    if (object.size() != 1)
    {
        messages::internalError(asyncResp->res);
        return;
    }
    callback(object.front().first);
}

inline void afterGetPowerControlAssociation(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const ServiceCallback& callback, const boost::system::error_code& ec,
    const dbus::utility::MapperEndPoints& endpoints)
{
    if (ec || std::ranges::find(endpoints, path) == endpoints.end())
    {
        messages::resourceNotFound(asyncResp->res, "Control", controlId);
        return;
    }
    dbus::utility::getDbusObject(
        std::string(path), std::array<std::string_view, 1>{interface},
        std::bind_front(afterGetServiceObject, asyncResp, callback));
}

inline void withService(const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
                        const std::optional<std::string>& chassisPath,
                        const ServiceCallback& callback)
{
    if (!chassisPath)
    {
        messages::resourceNotFound(asyncResp->res, "Chassis", chassisId);
        return;
    }
    // Existence requires BOTH the chassis association and the actual provider.
    // A matching URI alone must not fabricate a control on another platform.
    dbus::utility::getAssociationEndPoints(
        *chassisPath + "/power_controls",
        std::bind_front(afterGetPowerControlAssociation, asyncResp, callback));
}

inline bool completeGet(
    crow::Response& response, const boost::system::error_code& ec,
    const std::string& mode, const PowerProfiles& profiles = {},
    const std::string& profileStatus = "Unavailable")
{
    if (ec)
    {
        messages::serviceTemporarilyUnavailable(response, "5");
        return false;
    }
    if ((!mode.empty() && !isSupportedPowerMode(mode)) ||
        !validProfiles(profiles, profileStatus))
    {
        messages::internalError(response);
        return false;
    }
    populate(response.jsonValue, mode, profiles);
    return true;
}

inline void afterGetSensorValue(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const boost::system::error_code& ec, double value)
{
    if (ec)
    {
        BMCWEB_LOG_DEBUG("TotalLPU power sensor value not readable: {}", ec);
        return;
    }
    nlohmann::json& sensor = asyncResp->res.jsonValue["Sensor"];
    sensor["DataSourceUri"] = sensorUri;
    sensor["Reading"] =
        std::isfinite(value) ? nlohmann::json(value) : nlohmann::json(nullptr);
}

inline void afterGetSensorObject(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const boost::system::error_code& ec,
    const dbus::utility::MapperGetObject& object)
{
    // The excerpt is optional: without the sensor the control still reports
    // its power mode.
    if (ec || object.empty())
    {
        BMCWEB_LOG_DEBUG("TotalLPU power sensor not found");
        return;
    }
    dbus::utility::getProperty<double>(
        object.front().first, std::string(sensorPath),
        "xyz.openbmc_project.Sensor.Value", "Value",
        std::bind_front(afterGetSensorValue, asyncResp));
}

inline void getSensorExcerpt(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp)
{
    dbus::utility::getDbusObject(
        std::string(sensorPath),
        std::array<std::string_view, 1>{"xyz.openbmc_project.Sensor.Value"},
        std::bind_front(afterGetSensorObject, asyncResp));
}

inline void completeSet(crow::Response& response,
                        const boost::system::error_code& ec)
{
    if (ec)
    {
        if (ec.value() == EAGAIN)
        {
            messages::serviceTemporarilyUnavailable(response, "5");
        }
        else
        {
            messages::operationFailed(response);
        }
        return;
    }
    // The backend returns only after all 16 readbacks agree.
    messages::success(response);
}

inline void getPowerProfile(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& service)
{
    dbus::utility::async_method_call(
        [asyncResp](const boost::system::error_code& ec,
                    const ProfileSnapshot& snapshot) {
            // object_server returns a tuple as ONE D-Bus struct.
            const auto& [mode, profiles, profileStatus] = snapshot;
            if (completeGet(asyncResp->res, ec, mode, profiles, profileStatus))
            {
                getSensorExcerpt(asyncResp);
            }
        },
        service, std::string(path), std::string(interface), "GetPowerProfile");
}

inline void setPowerMode(const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
                         const std::string& mode,
                         const std::string& service)
{
    dbus::utility::async_method_call(
        [asyncResp](const boost::system::error_code& ec) {
            completeSet(asyncResp->res, ec);
        },
        service, std::string(path), std::string(interface), "SetPowerMode",
        mode);
}

inline void get(const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
                const std::optional<std::string>& chassisPath)
{
    withService(asyncResp, chassisPath,
                std::bind_front(getPowerProfile, asyncResp));
}

inline void patch(const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
                  const std::optional<std::string>& chassisPath,
                  const std::string& mode)
{
    withService(asyncResp, chassisPath,
                std::bind_front(setPowerMode, asyncResp, mode));
}
} // namespace redfish::lpu_power_mode
