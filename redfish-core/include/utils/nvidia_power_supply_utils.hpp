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

#include "async_resp.hpp"
#include "dbus_singleton.hpp"
#include "dbus_utility.hpp"
#include "dbus_utils.hpp"
#include "error_messages.hpp"
#include "generated/enums/resource.hpp"
#include "logging.hpp"
#include "str_utility.hpp"
#include "utils/dbus_utils.hpp"

#include <boost/container/flat_map.hpp>
#include <boost/system/error_code.hpp>
#include <boost/url/format.hpp>
#include <sdbusplus/asio/property.hpp>
#include <sdbusplus/unpack_properties.hpp>

#include <array>
#include <cerrno>
#include <format>
#include <functional>
#include <string>
#include <string_view>
#include <variant>
namespace redfish
{
// Forward declaration
inline void getValidPowerSupplyPath(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisId, const std::string& powerSupplyId,
    std::function<void(const std::string& powerSupplyPath,
                       const std::string& service)>&& callback);
namespace nvidia_power_supply_utils
{

// Fault states associated with a power supply, folded into Status.Health
constexpr std::array<std::string_view, 4> faultAssociations = {
    "over_current", "over_voltage", "under_voltage", "over_temperature"};

inline void afterPowerSupplyFaultProperties(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const boost::system::error_code& ec,
    const dbus::utility::DBusPropertiesMap& properties)
{
    if (ec)
    {
        BMCWEB_LOG_DEBUG("Power supply fault object read failed: {}", ec);
        return;
    }
    const bool* available = nullptr;
    const std::string* health = nullptr;
    const bool success = sdbusplus::unpackPropertiesNoThrow(
        dbus_utils::UnpackErrorPrinter(), properties, "Available", available,
        "Health", health);
    // Only an available sample can report a fault.
    if (!success || health == nullptr || available == nullptr || !*available)
    {
        return;
    }
    nlohmann::json& status = asyncResp->res.jsonValue["Status"]["Health"];
    if (health->ends_with(".Critical"))
    {
        status = resource::Health::Critical;
    }
    else if (health->ends_with(".Warning") &&
             status != resource::Health::Critical)
    {
        status = resource::Health::Warning;
    }
}

inline void afterPowerSupplyFaultObject(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& path, const boost::system::error_code& ec,
    const dbus::utility::MapperGetObject& object)
{
    if (ec || object.empty())
    {
        return;
    }
    dbus::utility::getAllProperties(
        object.front().first, path, "",
        std::bind_front(afterPowerSupplyFaultProperties, asyncResp));
}

inline void afterPowerSupplyFaultEndpoints(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const boost::system::error_code& ec,
    const dbus::utility::MapperEndPoints& endpoints)
{
    if (ec)
    {
        // The association is optional.
        return;
    }
    constexpr std::array<std::string_view, 1> interfaces = {
        "xyz.openbmc_project.State.Decorator.Health"};
    for (const std::string& path : endpoints)
    {
        dbus::utility::getDbusObject(
            path, interfaces,
            std::bind_front(afterPowerSupplyFaultObject, asyncResp, path));
    }
}

inline void getNvidiaPowerSupplyFaultHealth(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& path)
{
    for (std::string_view association : faultAssociations)
    {
        dbus::utility::getAssociationEndPoints(
            std::format("{}/{}", path, association),
            std::bind_front(afterPowerSupplyFaultEndpoints, asyncResp));
    }
}

/**
 * @brief Fill or override properties of power supply uri
 * as expected
 */
inline void getNvidiaPowerSupply(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& service, const std::string& path,
    const std::string& powerSupplyId, const std::string& chassisId)
{
    asyncResp->res.jsonValue["Name"] = powerSupplyId;
    dbus::utility::getProperty<std::string>(
        service, path, "com.nvidia.PowerSupply.PowerSupplyInfo",
        "PowerSupplyType",
        [asyncResp](const boost::system::error_code& ec,
                    const std::string& property) {
            if (ec)
            {
                if (ec.value() != EBADR)
                {
                    BMCWEB_LOG_ERROR("DBUS response error for State {}",
                                     ec.value());
                    messages::internalError(asyncResp->res);
                }
                return;
            }
            asyncResp->res.jsonValue["PowerSupplyType"] =
                redfish::dbus_utils::toPowerSupplyType(property);
        });

    std::string powerSupplyURI = "/redfish/v1/Chassis/";
    powerSupplyURI += chassisId;
    powerSupplyURI += "/PowerSubsystem/PowerSupplies/";
    powerSupplyURI += powerSupplyId;
    std::string powerSupplyMetricURI = powerSupplyURI;
    powerSupplyMetricURI += "/Metrics";
    asyncResp->res.jsonValue["Metrics"] = {{"@odata.id", powerSupplyMetricURI}};
    getNvidiaPowerSupplyFaultHealth(asyncResp, path);
}

inline void handleNvidiaPowerSupplySensorProperties(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisId, const std::string& sensorPath,
    const boost::system::error_code& ec,
    const dbus::utility::DBusPropertiesMap& properties)
{
    if (ec)
    {
        messages::internalError(asyncResp->res);
        BMCWEB_LOG_ERROR(
            "Error in Fetching sensor data in getNvidiaPowerSupplyMetrics",
            ec.message());
        return;
    }
    auto it = std::ranges::find_if(properties, [](const auto& property) {
        return property.first == "Value";
    });
    if (it != properties.end())
    {
        const double* attributeValue = std::get_if<double>(&it->second);
        if (attributeValue != nullptr)
        {
            std::vector<std::string> split;
            split.reserve(6);
            bmcweb::split(split, sensorPath, '/');
            if (split.size() >= 6)
            {
                const std::string& sensorType = split[4];
                const std::string& sensorName = split[5];
                std::string sensorURI =
                    boost::urls::format(
                        "/redfish/v1/Chassis/{}/Sensors/{}", chassisId,
                        sensorName)
                        .buffer();
                if (sensorType == "temperature")
                {
                    asyncResp->res.jsonValue["TemperatureCelsius"] = {
                        {"Reading", *attributeValue},
                        {"DataSourceUri", sensorURI},
                    };
                }
                else if (BMCWEB_LPU_POWER_RESET && sensorType == "power")
                {
                    nlohmann::json reading = {{"Reading", *attributeValue},
                                              {"DataSourceUri", sensorURI}};
                    if (sensorName.find("OutputPower") != std::string::npos)
                    {
                        nlohmann::json& railPower =
                            asyncResp->res.jsonValue["RailPowerWatts"];
                        if (!railPower.is_array())
                        {
                            railPower = nlohmann::json::array();
                        }
                        railPower.push_back(std::move(reading));
                    }
                    else
                    {
                        asyncResp->res.jsonValue["InputPowerWatts"] =
                            std::move(reading);
                    }
                }
                else if (sensorType == "power")
                {
                    asyncResp->res.jsonValue["OutputPowerWatts"] = {
                        {"Reading", *attributeValue},
                        {"DataSourceUri", sensorURI},
                    };
                }
                else if (BMCWEB_LPU_POWER_RESET && sensorType == "current")
                {
                    nlohmann::json reading = {{"Reading", *attributeValue},
                                              {"DataSourceUri", sensorURI}};
                    asyncResp->res.jsonValue["InputCurrentAmps"] = reading;
                    nlohmann::json& railCurrent =
                        asyncResp->res.jsonValue["RailCurrentAmps"];
                    if (!railCurrent.is_array())
                    {
                        railCurrent = nlohmann::json::array();
                    }
                    railCurrent.push_back(std::move(reading));
                }
                else if (BMCWEB_LPU_POWER_RESET && sensorType == "voltage")
                {
                    nlohmann::json reading = {{"Reading", *attributeValue},
                                              {"DataSourceUri", sensorURI}};
                    if (sensorName.find("Input") != std::string::npos)
                    {
                        asyncResp->res.jsonValue["InputVoltage"] = reading;
                    }
                    else
                    {
                        nlohmann::json& railVoltage =
                            asyncResp->res.jsonValue["RailVoltage"];
                        if (!railVoltage.is_array())
                        {
                            railVoltage = nlohmann::json::array();
                        }
                        railVoltage.push_back(std::move(reading));
                    }
                }
            }
        }
    }
}

inline void getNvidiaPowerSupplyMetrics(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisId, const std::string& powerSupplyId,
    const std::string& powerSupplyPath)
{
    asyncResp->res.jsonValue["@odata.type"] =
        "#PowerSupplyMetrics.v1_0_1.PowerSupplyMetrics";
    std::string name = powerSupplyId + " Power Supply Metrics";
    asyncResp->res.jsonValue["Name"] = name;
    asyncResp->res.jsonValue["Id"] = "Metrics";
    asyncResp->res.jsonValue["@odata.id"] = boost::urls::format(
        "/redfish/v1/Chassis/{}/PowerSubsystem/PowerSupplies/{}/Metrics",
        chassisId, powerSupplyId);
    // Construct the association path by appending "/all_sensors"
    std::string sensorsAssociationPath = powerSupplyPath + "/all_sensors";
    // Retrieve all associated sensor objects
    dbus::utility::getAssociationEndPoints(
        sensorsAssociationPath,
        [asyncResp,
         chassisId](const boost::system::error_code& ec,
                    const dbus::utility::MapperEndPoints& sensorPaths) {
            if (ec)
            {
                // The mapper omits associations whose sensor endpoints are
                // unavailable. Metrics readings are optional in that case.
                if (ec.value() != EBADR)
                {
                    messages::internalError(asyncResp->res);
                    BMCWEB_LOG_ERROR(
                        "callback for getAssociationEndPoints in getNvidiaPowerSupplyMetrics fails: {}",
                        ec.message());
                }
                return;
            }
            // Iterate through the sensor paths to extract relevant data
            for (const std::string& sensorPath : sensorPaths)
            {
                constexpr std::array<std::string_view, 1>
                    sensorValueInterface = {
                        "xyz.openbmc_project.Sensor.Value"};
                // Filter on Sensor.Value so the mapper cannot be returned as
                // the owning service: it reports itself on sensor paths that
                // carry associations, but serves no properties there.
                dbus::utility::getDbusObject(
                    sensorPath, sensorValueInterface,
                    [asyncResp, chassisId,
                     sensorPath](const boost::system::error_code& ec2,
                                 const dbus::utility::MapperGetObject& object) {
                        if (ec2 || object.empty())
                        {
                            messages::internalError(asyncResp->res);
                            BMCWEB_LOG_ERROR(
                                "callback for getDbusObject in getNvidiaPowerSupplyMetrics fails: ",
                                ec2.message());
                            return;
                        }
                        const std::string& serviceName = object.begin()->first;
                        // Fetch sensor data
                        dbus::utility::getAllProperties(
                            serviceName, sensorPath,
                            "xyz.openbmc_project.Sensor.Value",
                            std::bind_front(
                                handleNvidiaPowerSupplySensorProperties,
                                asyncResp, chassisId, sensorPath));
                    });
            }
        });
}

inline void doPowerSupplyMetricsGet(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisId, const std::string& powerSupplyId,
    const std::optional<std::string>& validChassisPath)
{
    if (!validChassisPath)
    {
        messages::resourceNotFound(asyncResp->res, "Chassis", chassisId);
        return;
    }

    // Get the correct Path and Service that match the input parameters
    getValidPowerSupplyPath(
        asyncResp, chassisId, powerSupplyId,
        [asyncResp, chassisId,
         powerSupplyId](const std::string& powerSupplyPath,
                        const std::string& /*service*/) {
            redfish::nvidia_power_supply_utils::getNvidiaPowerSupplyMetrics(
                asyncResp, chassisId, powerSupplyId, powerSupplyPath);
        });
}

} // namespace nvidia_power_supply_utils
} // namespace redfish
