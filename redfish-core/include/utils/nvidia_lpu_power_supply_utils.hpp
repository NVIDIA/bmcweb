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

#include "async_resp.hpp"
#include "dbus_utility.hpp"
#include "error_messages.hpp"
#include "logging.hpp"
#include "str_utility.hpp"
#include "utils/nvidia_power_supply_utils.hpp"

#include <boost/system/error_code.hpp>
#include <boost/url/format.hpp>
#include <nlohmann/json.hpp>

#include <array>
#include <cerrno>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace redfish
{
namespace nvidia_lpu_power_supply_utils
{

inline bool isLpuModuleChassis(const std::string& chassisId)
{
    return chassisId.starts_with("HGX_LPU_Module_");
}

inline std::string getLpuPowerSupplyMetricName(const std::string& chassisId,
                                               const std::string& powerSupplyId)
{
    std::string railId = powerSupplyId;
    if (powerSupplyId.starts_with("LPU_"))
    {
        const std::size_t first = powerSupplyId.find('_');
        const std::size_t second = powerSupplyId.find('_', first + 1);
        if (second != std::string::npos && second + 1 < powerSupplyId.size())
        {
            railId = powerSupplyId.substr(second + 1);
        }
    }

    return chassisId + " PowerSubsystem PowerSupplies " + railId + " Metrics";
}

inline std::string getSensorValueService(
    const dbus::utility::MapperGetObject& object)
{
    for (const auto& [service, interfaces] : object)
    {
        for (const std::string& interface : interfaces)
        {
            if (interface == "xyz.openbmc_project.Sensor.Value")
            {
                return service;
            }
        }
    }

    return {};
}

inline void appendReading(nlohmann::json& jsonValue, std::string_view property,
                          nlohmann::json&& reading)
{
    nlohmann::json& readings = jsonValue[std::string(property)];
    if (!readings.is_array())
    {
        readings = nlohmann::json::array();
    }
    readings.push_back(std::move(reading));
}

inline void addSensorReading(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisId, const std::string& sensorPath, double value)
{
    std::vector<std::string> split;
    split.reserve(6);
    bmcweb::split(split, sensorPath, '/');
    if (split.size() < 6)
    {
        return;
    }

    const std::string& sensorType = split[4];
    const std::string& sensorName = split[5];
    std::string sensorURI =
        boost::urls::format("/redfish/v1/Chassis/{}/Sensors/{}", chassisId,
                            sensorName)
            .buffer();
    nlohmann::json reading = {{"Reading", value}, {"DataSourceUri", sensorURI}};

    if (sensorType == "temperature")
    {
        asyncResp->res.jsonValue["TemperatureCelsius"] = std::move(reading);
    }
    else if (sensorType == "power")
    {
        asyncResp->res.jsonValue["OutputPowerWatts"] = std::move(reading);
    }
    else if (sensorType == "current")
    {
        appendReading(asyncResp->res.jsonValue, "RailCurrentAmps",
                      std::move(reading));
    }
    else if (sensorType == "voltage")
    {
        if (sensorName.find("Input") != std::string::npos)
        {
            asyncResp->res.jsonValue["InputVoltage"] = std::move(reading);
        }
        else
        {
            appendReading(asyncResp->res.jsonValue, "RailVoltage",
                          std::move(reading));
        }
    }
}

inline void getNvidiaLpuPowerSupplyMetrics(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisId, const std::string& powerSupplyId,
    const std::string& powerSupplyPath)
{
    asyncResp->res.jsonValue["@odata.type"] =
        "#PowerSupplyMetrics.v1_0_1.PowerSupplyMetrics";
    asyncResp->res.jsonValue["Name"] =
        getLpuPowerSupplyMetricName(chassisId, powerSupplyId);
    asyncResp->res.jsonValue["Id"] = "Metrics";
    asyncResp->res.jsonValue["@odata.id"] = boost::urls::format(
        "/redfish/v1/Chassis/{}/PowerSubsystem/PowerSupplies/{}/Metrics",
        chassisId, powerSupplyId);

    std::string sensorsAssociationPath = powerSupplyPath + "/all_sensors";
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
                        "callback for getAssociationEndPoints in getNvidiaLpuPowerSupplyMetrics fails: {}",
                        ec.message());
                }
                return;
            }

            constexpr std::array<std::string_view, 1> sensorValueInterfaces = {
                "xyz.openbmc_project.Sensor.Value"};
            for (const std::string& sensorPath : sensorPaths)
            {
                dbus::utility::getDbusObject(
                    sensorPath, sensorValueInterfaces,
                    [asyncResp, chassisId,
                     sensorPath](const boost::system::error_code& ec2,
                                 const dbus::utility::MapperGetObject& object) {
                        if (ec2 || object.empty())
                        {
                            messages::internalError(asyncResp->res);
                            BMCWEB_LOG_ERROR(
                                "callback for getDbusObject in getNvidiaLpuPowerSupplyMetrics fails: {}",
                                ec2.message());
                            return;
                        }

                        std::string serviceName = getSensorValueService(object);
                        if (serviceName.empty())
                        {
                            messages::internalError(asyncResp->res);
                            BMCWEB_LOG_ERROR(
                                "No Sensor.Value service found for {} in getNvidiaLpuPowerSupplyMetrics",
                                sensorPath);
                            return;
                        }

                        dbus::utility::getAllProperties(
                            serviceName, sensorPath, "",
                            [asyncResp, chassisId,
                             sensorPath](const boost::system::error_code& ec3,
                                         const dbus::utility::DBusPropertiesMap&
                                             properties) {
                                if (ec3)
                                {
                                    messages::internalError(asyncResp->res);
                                    BMCWEB_LOG_ERROR(
                                        "Error fetching sensor data in getNvidiaLpuPowerSupplyMetrics: {}",
                                        ec3.message());
                                    return;
                                }

                                for (const auto& [propertyName, propertyValue] :
                                     properties)
                                {
                                    if (propertyName != "Value")
                                    {
                                        continue;
                                    }

                                    const double* value =
                                        std::get_if<double>(&propertyValue);
                                    if (value == nullptr)
                                    {
                                        return;
                                    }

                                    addSensorReading(asyncResp, chassisId,
                                                     sensorPath, *value);
                                    return;
                                }
                            });
                    });
            }
        });
}

inline void doLpuPowerSupplyMetricsGet(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisId, const std::string& powerSupplyId,
    const std::optional<std::string>& validChassisPath)
{
    if (!validChassisPath)
    {
        messages::resourceNotFound(asyncResp->res, "Chassis", chassisId);
        return;
    }

    getValidPowerSupplyPath(
        asyncResp, chassisId, powerSupplyId,
        [asyncResp, chassisId,
         powerSupplyId](const std::string& powerSupplyPath,
                        const std::string& /*service*/) {
            redfish::nvidia_lpu_power_supply_utils::
                getNvidiaLpuPowerSupplyMetrics(asyncResp, chassisId,
                                               powerSupplyId, powerSupplyPath);
        });
}

} // namespace nvidia_lpu_power_supply_utils
} // namespace redfish
