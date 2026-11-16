// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright OpenBMC Authors
#include "utils/sensor_utils.hpp"

#include <limits>
#include <string>

#include <gtest/gtest.h>

namespace redfish::sensor_utils
{
namespace
{

TEST(SplitSensorNameAndType, Type)
{
    EXPECT_EQ(splitSensorNameAndType("fantach_foo_1").first, "fan_tach");
    EXPECT_EQ(splitSensorNameAndType("temperature_foo2").first, "temperature");
}

TEST(SplitSensorNameAndType, Name)
{
    EXPECT_EQ(splitSensorNameAndType("fantach_foo_1").second, "foo_1");
    EXPECT_EQ(splitSensorNameAndType("temperature_foo2").second, "foo2");
}

TEST(SplitSensorNameAndType, Error)
{
    EXPECT_TRUE(splitSensorNameAndType("fantach").first.empty());
    EXPECT_TRUE(splitSensorNameAndType("temperature").second.empty());
}

TEST(GetSensorId, Success)
{
    std::string sensorId;

    sensorId = getSensorId("fan0_0", "fan_tach");
    EXPECT_EQ(sensorId, "fantach_fan0_0");

    sensorId = getSensorId("0_1", "fan_pwm");
    EXPECT_EQ(sensorId, "fanpwm_0_1");

    sensorId = getSensorId("fan2", "fan_tach");
    EXPECT_EQ(sensorId, "fantach_fan2");

    sensorId = getSensorId("fan_3", "fan_tach");
    EXPECT_EQ(sensorId, "fantach_fan_3");

    sensorId = getSensorId("temp2", "temperature");
    EXPECT_EQ(sensorId, "temperature_temp2");
}

TEST(ChassisSubNodeToString, Success)
{
    std::string subNodeStr;

    subNodeStr = chassisSubNodeToString(ChassisSubNode::powerNode);
    EXPECT_EQ(subNodeStr, "Power");

    subNodeStr = chassisSubNodeToString(ChassisSubNode::sensorsNode);
    EXPECT_EQ(subNodeStr, "Sensors");

    subNodeStr = chassisSubNodeToString(ChassisSubNode::thermalNode);
    EXPECT_EQ(subNodeStr, "Thermal");

    subNodeStr = chassisSubNodeToString(ChassisSubNode::thermalMetricsNode);
    EXPECT_EQ(subNodeStr, "ThermalMetrics");

    subNodeStr = chassisSubNodeToString(ChassisSubNode::unknownNode);
    EXPECT_EQ(subNodeStr, "");
}

TEST(ChassisSubNodeFromString, Success)
{
    ChassisSubNode subNode = ChassisSubNode::unknownNode;

    subNode = chassisSubNodeFromString("Power");
    EXPECT_EQ(subNode, ChassisSubNode::powerNode);

    subNode = chassisSubNodeFromString("Sensors");
    EXPECT_EQ(subNode, ChassisSubNode::sensorsNode);

    subNode = chassisSubNodeFromString("Thermal");
    EXPECT_EQ(subNode, ChassisSubNode::thermalNode);

    subNode = chassisSubNodeFromString("ThermalMetrics");
    EXPECT_EQ(subNode, ChassisSubNode::thermalMetricsNode);

    subNode = chassisSubNodeFromString("BadNode");
    EXPECT_EQ(subNode, ChassisSubNode::unknownNode);

    subNode = chassisSubNodeFromString("");
    EXPECT_EQ(subNode, ChassisSubNode::unknownNode);
}

TEST(IsExcerptNode, True)
{
    EXPECT_TRUE(isExcerptNode(ChassisSubNode::thermalMetricsNode));
}

TEST(IsExcerptNode, False)
{
    EXPECT_FALSE(isExcerptNode(ChassisSubNode::sensorsNode));
    EXPECT_FALSE(isExcerptNode(ChassisSubNode::powerNode));
    EXPECT_FALSE(isExcerptNode(ChassisSubNode::thermalNode));
    EXPECT_FALSE(isExcerptNode(ChassisSubNode::unknownNode));
}

TEST(ObjectPropertiesToJson, FunctionalSensorIsEnabledAndOk)
{
    dbus::utility::DBusPropertiesMap properties;
    properties.emplace_back("Value", 24.5);
    properties.emplace_back("Functional", true);

    nlohmann::json sensorJson;
    objectPropertiesToJson("GPU_5_TEMP_0", "temperature",
                           ChassisSubNode::sensorsNode, properties, sensorJson,
                           nullptr);

    EXPECT_EQ(sensorJson["Status"]["State"], "Enabled");
    EXPECT_EQ(sensorJson["Status"]["Health"], "OK");
}

TEST(ObjectPropertiesToJson, NonFunctionalSensorIsAbsentAndCritical)
{
    dbus::utility::DBusPropertiesMap properties;
    properties.emplace_back("Value", std::numeric_limits<double>::quiet_NaN());
    properties.emplace_back("Functional", false);

    nlohmann::json sensorJson;
    objectPropertiesToJson("GPU_5_TEMP_0", "temperature",
                           ChassisSubNode::sensorsNode, properties, sensorJson,
                           nullptr);

    EXPECT_EQ(sensorJson["Status"]["State"], "Absent");
    EXPECT_EQ(sensorJson["Status"]["Health"], "Critical");
}

TEST(ObjectPropertiesToJson, NonFunctionalOverridesWarningAlarm)
{
    dbus::utility::DBusPropertiesMap properties;
    properties.emplace_back("Value", std::numeric_limits<double>::quiet_NaN());
    properties.emplace_back("WarningAlarmHigh", true);
    properties.emplace_back("Functional", false);

    nlohmann::json sensorJson;
    objectPropertiesToJson("GPU_5_TEMP_0", "temperature",
                           ChassisSubNode::sensorsNode, properties, sensorJson,
                           nullptr);

    EXPECT_EQ(sensorJson["Status"]["State"], "Absent");
    EXPECT_EQ(sensorJson["Status"]["Health"], "Critical");
}

TEST(SensorFunctionalHealth, FaultIsCriticalAndPreservesAvailabilityState)
{
    nlohmann::json sensorJson;
    dbus::utility::DBusPropertiesMap properties = {
        {"Available", false}, {"Functional", false}, {"Value", 0.0}};
    objectPropertiesToJson("LeakDetector", "voltage",
                           ChassisSubNode::sensorsNode, properties, sensorJson,
                           nullptr);
    EXPECT_EQ(sensorJson["Status"]["Health"], "Critical");
    EXPECT_EQ(sensorJson["Status"]["State"], "UnavailableOffline");
    EXPECT_EQ(sensorJson["Reading"], 0.0);
}

TEST(SensorFunctionalHealth, FaultOverridesWarningAlarm)
{
    nlohmann::json sensorJson;
    dbus::utility::DBusPropertiesMap properties = {{"Functional", false},
                                                   {"WarningAlarmLow", true}};
    sensorJson["Status"]["Health"] = getHealth(sensorJson, properties, nullptr);
    EXPECT_EQ(sensorJson["Status"]["Health"], "Critical");
}

TEST(SensorFunctionalHealth, FaultOverridesExistingWarning)
{
    nlohmann::json sensorJson;
    sensorJson["Status"]["Health"] = "Warning";
    dbus::utility::DBusPropertiesMap properties = {{"Functional", false}};
    sensorJson["Status"]["Health"] = getHealth(sensorJson, properties, nullptr);
    EXPECT_EQ(sensorJson["Status"]["Health"], "Critical");
}

TEST(SensorFunctionalHealth, FaultDoesNotChangeAbsentInventoryState)
{
    nlohmann::json sensorJson;
    InventoryItem inventory("/xyz/openbmc_project/inventory/LeakDetector");
    inventory.isPresent = false;
    dbus::utility::DBusPropertiesMap properties = {{"Available", false},
                                                   {"Functional", false}};
    objectPropertiesToJson("LeakDetector", "voltage",
                           ChassisSubNode::sensorsNode, properties, sensorJson,
                           &inventory);
    EXPECT_EQ(sensorJson["Status"]["Health"], "Critical");
    EXPECT_EQ(sensorJson["Status"]["State"], "Absent");
}

TEST(SensorFunctionalHealth, HealthyAndMissingFunctionalRemainOK)
{
    for (const dbus::utility::DBusPropertiesMap& properties :
         {dbus::utility::DBusPropertiesMap{},
          dbus::utility::DBusPropertiesMap{{"Functional", true}}})
    {
        nlohmann::json sensorJson;
        sensorJson["Status"]["Health"] =
            getHealth(sensorJson, properties, nullptr);
        EXPECT_EQ(sensorJson["Status"]["Health"], "OK");
    }
}

TEST(SensorFunctionalHealth, HealthySensorPreservesThresholdAndAggregateHealth)
{
    for (const char* health : {"Warning", "Critical"})
    {
        nlohmann::json sensorJson;
        sensorJson["Status"]["Health"] = health;
        dbus::utility::DBusPropertiesMap properties = {{"Functional", true}};
        sensorJson["Status"]["Health"] =
            getHealth(sensorJson, properties, nullptr);
        EXPECT_EQ(sensorJson["Status"]["Health"], health);
    }
    for (const char* alarm : {"CriticalAlarmLow", "CriticalAlarmHigh"})
    {
        nlohmann::json sensorJson;
        dbus::utility::DBusPropertiesMap properties = {{"Functional", true},
                                                       {alarm, true}};
        sensorJson["Status"]["Health"] =
            getHealth(sensorJson, properties, nullptr);
        EXPECT_EQ(sensorJson["Status"]["Health"], "Critical");
    }
}

TEST(SensorFunctionalHealth, FaultRetainsAbsentWhenAvailabilityIsNotFalse)
{
    for (const dbus::utility::DBusPropertiesMap& properties :
         {dbus::utility::DBusPropertiesMap{{"Functional", false}},
          dbus::utility::DBusPropertiesMap{{"Available", true},
                                           {"Functional", false}}})
    {
        nlohmann::json sensorJson;
        objectPropertiesToJson("LeakDetector", "voltage",
                               ChassisSubNode::sensorsNode, properties,
                               sensorJson, nullptr);
        EXPECT_EQ(sensorJson["Status"]["State"], "Absent");
        EXPECT_EQ(sensorJson["Status"]["Health"], "Critical");
    }
}

TEST(SensorFunctionalHealth, RecoveredSensorReturnsToEnabledOK)
{
    // Each GET builds a fresh response after the producer recovers.
    nlohmann::json sensorJson;
    dbus::utility::DBusPropertiesMap properties = {
        {"Available", true}, {"Functional", true}, {"Value", 2.0}};
    objectPropertiesToJson("LeakDetector", "voltage",
                           ChassisSubNode::sensorsNode, properties, sensorJson,
                           nullptr);
    EXPECT_EQ(sensorJson["Status"]["Health"], "OK");
    EXPECT_EQ(sensorJson["Status"]["State"], "Enabled");
}

} // namespace
} // namespace redfish::sensor_utils
