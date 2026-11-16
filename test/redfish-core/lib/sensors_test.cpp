// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright OpenBMC Authors
#include "dbus_utility.hpp"
#include "sensors.hpp"
#include "utils/sensor_utils.hpp"

#include <nlohmann/json.hpp>

#include <limits>

#include <gtest/gtest.h>

namespace redfish
{
namespace
{

TEST(ObjectInterfacesToJson, NonFunctionalSensorIsAbsentAndCritical)
{
    // Sensor.Value comes after OperationalStatus, so a per-interface build
    // would reset State to Enabled.
    dbus::utility::DBusInterfacesMap interfaces;
    interfaces.emplace_back(
        "xyz.openbmc_project.State.Decorator.OperationalStatus",
        dbus::utility::DBusPropertiesMap{{"Functional", false}});
    interfaces.emplace_back(
        "xyz.openbmc_project.Sensor.Value",
        dbus::utility::DBusPropertiesMap{
            {"Value", std::numeric_limits<double>::quiet_NaN()}});

    nlohmann::json sensorJson;
    objectInterfacesToJson("GPU_5_TEMP_0", "temperature",
                           sensor_utils::ChassisSubNode::sensorsNode,
                           interfaces, sensorJson, nullptr);

    EXPECT_EQ(sensorJson["Status"]["State"], "Absent");
    EXPECT_EQ(sensorJson["Status"]["Health"], "Critical");
}

TEST(ObjectInterfacesToJson, UnavailableFaultRetainsStateAndCriticalHealth)
{
    dbus::utility::DBusInterfacesMap interfaces;
    interfaces.emplace_back(
        "xyz.openbmc_project.State.Decorator.OperationalStatus",
        dbus::utility::DBusPropertiesMap{{"Functional", false}});
    interfaces.emplace_back(
        "xyz.openbmc_project.State.Decorator.Availability",
        dbus::utility::DBusPropertiesMap{{"Available", false}});
    interfaces.emplace_back("xyz.openbmc_project.Sensor.Value",
                            dbus::utility::DBusPropertiesMap{{"Value", 0.0}});

    nlohmann::json sensorJson;
    objectInterfacesToJson("LeakDetector", "voltage",
                           sensor_utils::ChassisSubNode::sensorsNode,
                           interfaces, sensorJson, nullptr);
    EXPECT_EQ(sensorJson["Reading"], 0.0);
    EXPECT_EQ(sensorJson["Status"]["State"], "UnavailableOffline");
    EXPECT_EQ(sensorJson["Status"]["Health"], "Critical");
}

TEST(ObjectInterfacesToJson, UnavailableSensorIsUnavailableOffline)
{
    dbus::utility::DBusInterfacesMap interfaces;
    interfaces.emplace_back(
        "xyz.openbmc_project.State.Decorator.Availability",
        dbus::utility::DBusPropertiesMap{{"Available", false}});
    interfaces.emplace_back("xyz.openbmc_project.Sensor.Value",
                            dbus::utility::DBusPropertiesMap{{"Value", 24.5}});

    nlohmann::json sensorJson;
    objectInterfacesToJson("GPU_5_TEMP_0", "temperature",
                           sensor_utils::ChassisSubNode::sensorsNode,
                           interfaces, sensorJson, nullptr);

    EXPECT_EQ(sensorJson["Reading"], 24.5);
    EXPECT_EQ(sensorJson["Status"]["State"], "UnavailableOffline");
    EXPECT_EQ(sensorJson["Status"]["Health"], "OK");
}

} // namespace
} // namespace redfish
