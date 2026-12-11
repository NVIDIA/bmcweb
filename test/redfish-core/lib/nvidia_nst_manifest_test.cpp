/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES.
 * All rights reserved. SPDX-License-Identifier: Apache-2.0
 */
#include "async_resp.hpp"
#include "dbus_utility.hpp"
#include "http_response.hpp"
#include "nvidia_nst_manifest.hpp"

#include <boost/beast/http/status.hpp>
#include <boost/system/errc.hpp>
#include <boost/system/error_code.hpp>
#include <boost/system/linux_error.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

namespace redfish::nvidia_nst_manifest
{
namespace
{

/** A static sensor manifest as the schema database build writes it: keys
 *  the views do not serve (Revision, IanaId, the row's Description and
 *  Status) are present and must not leak. */
nlohmann::json staticManifest()
{
    return nlohmann::json::parse(R"({
      "Revision": "r1",
      "IanaId": 5703,
      "SensorTypes": {"1": {"Unit": "DegreesC", "Type": "float32",
                            "DataType": "float32", "Description": "T",
                            "Metadata": {"k": "v"}}},
      "Schemas": {"1": {"DeviceSchema": {"Name": "gpu", "Type": "GPU"},
                        "Sensors": {"1": {"Name": "die_temperature",
                                          "SensorTypeId": "1",
                                          "Periodms": 150,
                                          "Description": "d",
                                          "Status": "active"}}},
                  "2": {"DeviceSchema": {"Name": "cpu", "Type": "CPU"},
                        "Sensors": {"7": {"Name": "tdp",
                                          "SensorTypeId": "1",
                                          "Periodms": 500}}}}})");
}

DeviceInfo gpuDevice()
{
    DeviceInfo gpu;
    gpu.schemaId = 1;
    gpu.uuid = "0192-gpu";
    gpu.deviceId = "hw-gpu";
    gpu.sensorIds = {1};
    gpu.knobs = {{"GPUPower", knobIndexOmitted}};
    return gpu;
}

DeviceInfo cpuDevice()
{
    DeviceInfo cpu;
    cpu.schemaId = 2;
    cpu.uuid = "0192-cpu";
    cpu.deviceId = "hw-cpu";
    cpu.sensorIds = {7};
    cpu.knobs = {{"CPUPower", 0U}};
    return cpu;
}

TEST(NvidiaNstManifestCompose, SensorBodyJoinsDeviceIdsToCatalogRows)
{
    DeviceInfo gpu = gpuDevice();
    gpu.sensorIds = {1, 99};
    nlohmann::json out;
    composeSensorManifest(staticManifest(), {gpu}, out);
    ASSERT_EQ(out["SensorTypes"].size(), 1U);
    EXPECT_EQ(out["SensorTypes"][0]["Id"], "1");
    EXPECT_EQ(out["SensorTypes"][0]["Unit"], "DegreesC");
    EXPECT_EQ(out["SensorTypes"][0]["Metadata"]["k"], "v");
    // only the schema a present device uses is listed
    ASSERT_EQ(out["DeviceSchemas"].size(), 1U);
    EXPECT_EQ(out["DeviceSchemas"][0]["Id"], "1");
    EXPECT_EQ(out["DeviceSchemas"][0]["Name"], "gpu");
    ASSERT_EQ(out["Devices"].size(), 1U);
    EXPECT_EQ(out["Devices"][0]["Id"], "0192-gpu");
    EXPECT_EQ(out["Devices"][0]["SchemaId"], "1");
    const nlohmann::json& sensors = out["Devices"][0]["Sensors"];
    ASSERT_EQ(sensors.size(), 2U);
    EXPECT_EQ(sensors[0]["SensorId"], 1);
    EXPECT_EQ(sensors[0]["Name"], "die_temperature");
    EXPECT_EQ(sensors[0]["SensorTypeId"], "1");
    EXPECT_EQ(sensors[0]["Periodms"], 150);
    EXPECT_EQ(sensors[0]["Enabled"], true);
    // an id the catalog does not know is listed with its id only
    EXPECT_EQ(sensors[1]["SensorId"], 99);
    EXPECT_FALSE(sensors[1].contains("Name"));
}

TEST(NvidiaNstManifestCompose, SensorBodyCarriesOnlyTheSpecifiedMembers)
{
    nlohmann::json out;
    composeSensorManifest(staticManifest(), {gpuDevice()}, out);
    // the three arrays of the specification, nothing else
    ASSERT_EQ(out.size(), 3U);
    EXPECT_TRUE(out["SensorTypes"].is_array());
    EXPECT_TRUE(out["DeviceSchemas"].is_array());
    EXPECT_TRUE(out["Devices"].is_array());
    EXPECT_FALSE(out.contains("DeviceSchema"));
    // Id, Unit, Type, DataType, Description, Metadata
    const nlohmann::json& type = out["SensorTypes"][0];
    EXPECT_EQ(type.size(), 6U);
    for (const char* member :
         {"Id", "Unit", "Type", "DataType", "Description", "Metadata"})
    {
        EXPECT_TRUE(type.contains(member)) << member;
    }
    // Id and the members the file has a value for (Name, Type); the
    // others of the specification are left out, nothing else is added
    const nlohmann::json& schema = out["DeviceSchemas"][0];
    EXPECT_EQ(schema.size(), 3U);
    EXPECT_EQ(schema["Id"], "1");
    EXPECT_EQ(schema["Name"], "gpu");
    EXPECT_EQ(schema["Type"], "GPU");
    // Id, SchemaId, Sensors
    const nlohmann::json& device = out["Devices"][0];
    EXPECT_EQ(device.size(), 3U);
    // SensorId, SensorTypeId, Periodms, Name, Enabled: the row's
    // Description and Status in the file are not served
    const nlohmann::json& row = device["Sensors"][0];
    EXPECT_EQ(row.size(), 5U);
    for (const char* member :
         {"SensorId", "SensorTypeId", "Periodms", "Name", "Enabled"})
    {
        EXPECT_TRUE(row.contains(member)) << member;
    }
    EXPECT_FALSE(row.contains("Description"));
    EXPECT_FALSE(row.contains("Status"));
    // nothing of the file's own top level leaks
    EXPECT_EQ(out.dump().find("\"Revision\""), std::string::npos);
    EXPECT_EQ(out.dump().find("IanaId"), std::string::npos);
}

TEST(NvidiaNstManifestCompose, DeviceSchemaMembersWithoutAValueAreLeftOut)
{
    // schema 1 has every member, two of them empty; schema 2 has none
    const nlohmann::json manifest = nlohmann::json::parse(R"({
      "Schemas": {"1": {"DeviceSchema": {"Name": "gpu", "Version": "1",
                                         "Type": "GPU",
                                         "Manufacturer": "NVIDIA",
                                         "Model": "", "HWRevision": ""}},
                  "2": {"DeviceSchema": {}},
                  "3": {"DeviceSchema": {"Name": "board", "Version": "2",
                                         "Type": "Board",
                                         "Manufacturer": "NVIDIA",
                                         "Model": "M1",
                                         "HWRevision": "A0"}}}})");
    DeviceInfo one;
    one.schemaId = 1;
    one.uuid = "uuid-1";
    DeviceInfo two;
    two.schemaId = 2;
    two.uuid = "uuid-2";
    DeviceInfo three;
    three.schemaId = 3;
    three.uuid = "uuid-3";
    nlohmann::json out;
    composeSensorManifest(manifest, {one, two, three}, out);
    ASSERT_EQ(out["DeviceSchemas"].size(), 3U);

    // an empty member is absent, a non-empty one is present
    const nlohmann::json& first = out["DeviceSchemas"][0];
    EXPECT_EQ(first["Id"], "1");
    EXPECT_EQ(first["Name"], "gpu");
    EXPECT_EQ(first["Version"], "1");
    EXPECT_EQ(first["Type"], "GPU");
    EXPECT_EQ(first["Manufacturer"], "NVIDIA");
    EXPECT_FALSE(first.contains("Model"));
    EXPECT_FALSE(first.contains("HWRevision"));
    EXPECT_EQ(first.size(), 5U);

    // Id is always there, also alone
    const nlohmann::json& second = out["DeviceSchemas"][1];
    EXPECT_EQ(second["Id"], "2");
    EXPECT_EQ(second.size(), 1U);

    // all seven when the file has a value for each
    const nlohmann::json& third = out["DeviceSchemas"][2];
    EXPECT_EQ(third.size(), 7U);
    EXPECT_EQ(third["Model"], "M1");
    EXPECT_EQ(third["HWRevision"], "A0");

    // no empty string anywhere in the device schemas
    EXPECT_EQ(out["DeviceSchemas"].dump().find("\"\""), std::string::npos);
}

TEST(NvidiaNstManifestCompose, ArraysHaveAFixedOrder)
{
    // identifiers "2" and "10": numeric order, not text order
    const nlohmann::json manifest = nlohmann::json::parse(R"({
      "SensorTypes": {"10": {"Unit": "W"}, "2": {"Unit": "V"},
                      "Power_W": {"Unit": "W"}},
      "Schemas": {"10": {"DeviceSchema": {"Name": "ten", "Version": 3}},
                  "2": {"DeviceSchema": {"Name": "two"}}}})");
    DeviceInfo a;
    a.schemaId = 10;
    a.uuid = "uuid-b";
    a.sensorIds = {7, 3, 5};
    DeviceInfo b;
    b.schemaId = 2;
    b.uuid = "uuid-a";
    b.sensorIds = {9, 1};
    // one more object with the UUID of the first: its sensors join it,
    // and an id both list (7) is one row
    DeviceInfo c;
    c.schemaId = 10;
    c.uuid = "uuid-b";
    c.sensorIds = {4, 7};

    nlohmann::json first;
    nlohmann::json second;
    composeSensorManifest(manifest, {a, b, c}, first);
    composeSensorManifest(manifest, {b, a, c}, second);
    EXPECT_EQ(first, second);
    EXPECT_EQ(first.dump(), second.dump());

    ASSERT_EQ(first["SensorTypes"].size(), 3U);
    EXPECT_EQ(first["SensorTypes"][0]["Id"], "2");
    EXPECT_EQ(first["SensorTypes"][1]["Id"], "10");
    EXPECT_EQ(first["SensorTypes"][2]["Id"], "Power_W");
    ASSERT_EQ(first["DeviceSchemas"].size(), 2U);
    EXPECT_EQ(first["DeviceSchemas"][0]["Id"], "2");
    EXPECT_EQ(first["DeviceSchemas"][1]["Id"], "10");
    // a number in the file is served as its text
    EXPECT_EQ(first["DeviceSchemas"][1]["Version"], "3");
    ASSERT_EQ(first["Devices"].size(), 2U);
    EXPECT_EQ(first["Devices"][0]["Id"], "uuid-a");
    EXPECT_EQ(first["Devices"][1]["Id"], "uuid-b");
    const nlohmann::json& sensors = first["Devices"][1]["Sensors"];
    ASSERT_EQ(sensors.size(), 4U);
    EXPECT_EQ(sensors[0]["SensorId"], 3);
    EXPECT_EQ(sensors[1]["SensorId"], 4);
    EXPECT_EQ(sensors[2]["SensorId"], 5);
    EXPECT_EQ(sensors[3]["SensorId"], 7);
}

TEST(NvidiaNstManifestCompose, EmptyInputs)
{
    nlohmann::json out;
    composeSensorManifest(nlohmann::json::object(), {}, out);
    EXPECT_TRUE(out["SensorTypes"].is_array());
    EXPECT_TRUE(out["SensorTypes"].empty());
    EXPECT_TRUE(out["DeviceSchemas"].is_array());
    EXPECT_TRUE(out["DeviceSchemas"].empty());
    EXPECT_TRUE(out["Devices"].is_array());
    EXPECT_TRUE(out["Devices"].empty());
    nlohmann::json knobs;
    composeKnobManifest({}, knobs);
    EXPECT_TRUE(knobs["Knobs"].is_array());
    EXPECT_TRUE(knobs["Knobs"].empty());
}

TEST(NvidiaNstManifestCompose, MissingStaticManifestServesIdsOnly)
{
    nlohmann::json out;
    composeSensorManifest(nlohmann::json::object(), {gpuDevice()}, out);
    EXPECT_TRUE(out["SensorTypes"].empty());
    // the schema the device names is listed with its id only
    ASSERT_EQ(out["DeviceSchemas"].size(), 1U);
    EXPECT_EQ(out["DeviceSchemas"][0]["Id"], "1");
    EXPECT_EQ(out["DeviceSchemas"][0].size(), 1U);
    ASSERT_EQ(out["Devices"].size(), 1U);
    EXPECT_EQ(out["Devices"][0]["Id"], "0192-gpu");
    const nlohmann::json& sensors = out["Devices"][0]["Sensors"];
    ASSERT_EQ(sensors.size(), 1U);
    EXPECT_EQ(sensors[0]["SensorId"], 1);
    EXPECT_FALSE(sensors[0].contains("Name"));
}

TEST(NvidiaNstManifestCompose, StaticManifestOfAnotherShapeIsNotRead)
{
    const nlohmann::json manifest =
        nlohmann::json::parse(R"({"SensorTypes": ["x"], "Schemas": "y"})");
    nlohmann::json out;
    composeSensorManifest(manifest, {gpuDevice()}, out);
    EXPECT_TRUE(out["SensorTypes"].empty());
    ASSERT_EQ(out["DeviceSchemas"].size(), 1U);
    EXPECT_EQ(out["DeviceSchemas"][0].size(), 1U);
    EXPECT_EQ(out["Devices"].size(), 1U);
}

TEST(NvidiaNstManifestCompose, SchemaTheStaticManifestDoesNotKnowIsTheIdOnly)
{
    // schema 99 is not in the static manifest; schema 1 is
    DeviceInfo other = gpuDevice();
    other.schemaId = 99;
    other.uuid = "0192-other";
    nlohmann::json out;
    composeSensorManifest(staticManifest(), {other, gpuDevice()}, out);
    ASSERT_EQ(out["DeviceSchemas"].size(), 2U);
    EXPECT_EQ(out["DeviceSchemas"][0]["Id"], "1");
    EXPECT_EQ(out["DeviceSchemas"][0]["Name"], "gpu");
    EXPECT_EQ(out["DeviceSchemas"][1]["Id"], "99");
    EXPECT_EQ(out["DeviceSchemas"][1].size(), 1U);
    // every SchemaId a device names has its row
    for (const nlohmann::json& device : out["Devices"])
    {
        const bool listed = std::ranges::any_of(
            out["DeviceSchemas"], [&device](const nlohmann::json& schema) {
                return schema["Id"] == device["SchemaId"];
            });
        EXPECT_TRUE(listed) << device["SchemaId"].dump();
    }
}

TEST(NvidiaNstManifestCompose, PeriodOutsideTheRangeIsServedLikeAMissingOne)
{
    const nlohmann::json manifest = nlohmann::json::parse(R"({
      "Schemas": {"1": {"Sensors": {
          "1": {"Name": "in_range", "Periodms": 150},
          "2": {"Name": "largest", "Periodms": 9223372036854775807},
          "3": {"Name": "above", "Periodms": 9223372036854775808},
          "4": {"Name": "negative", "Periodms": -5},
          "5": {"Name": "text", "Periodms": "150"},
          "6": {"Name": "missing"}}}}})");
    DeviceInfo d = gpuDevice();
    d.sensorIds = {1, 2, 3, 4, 5, 6};
    nlohmann::json out;
    composeSensorManifest(manifest, {d}, out);
    const nlohmann::json& sensors = out["Devices"][0]["Sensors"];
    ASSERT_EQ(sensors.size(), 6U);
    EXPECT_EQ(sensors[0]["Periodms"], 150);
    EXPECT_EQ(sensors[1]["Periodms"], 9223372036854775807LL);
    for (size_t i = 2; i < sensors.size(); ++i)
    {
        EXPECT_EQ(sensors[i]["Periodms"], 0) << sensors[i]["Name"].dump();
        EXPECT_TRUE(sensors[i]["Periodms"].is_number_integer());
    }
}

TEST(NvidiaNstManifestCompose, StatedPeriodIsServedInPlaceOfTheCatalogOne)
{
    // the catalog row of sensor 1 says 150 ms; the producer polls it at 999
    DeviceInfo gpu = gpuDevice();
    gpu.sensorPeriods = {{1, 999U}};
    nlohmann::json out;
    composeSensorManifest(staticManifest(), {gpu}, out);
    const nlohmann::json& row = out["Devices"][0]["Sensors"][0];
    EXPECT_EQ(row["SensorId"], 1);
    EXPECT_EQ(row["Periodms"], 999);
    EXPECT_TRUE(row["Periodms"].is_number_integer());
    // the largest value the property can carry is served as it is
    gpu.sensorPeriods = {{1, 4294967295U}};
    composeSensorManifest(staticManifest(), {gpu}, out);
    EXPECT_EQ(out["Devices"][0]["Sensors"][0]["Periodms"], 4294967295LL);
}

TEST(NvidiaNstManifestCompose, SensorWithNoStatedPeriodKeepsTheCatalogOne)
{
    // no SensorPeriods at all (a producer older than the property)
    nlohmann::json out;
    composeSensorManifest(staticManifest(), {gpuDevice()}, out);
    EXPECT_EQ(out["Devices"][0]["Sensors"][0]["Periodms"], 150);
    // an entry with period 0 states nothing; neither does an entry for
    // another sensor, nor one for a sensor the device does not list
    DeviceInfo gpu = gpuDevice();
    gpu.sensorPeriods = {{1, 0U}, {2, 40U}};
    composeSensorManifest(staticManifest(), {gpu}, out);
    ASSERT_EQ(out["Devices"][0]["Sensors"].size(), 1U);
    EXPECT_EQ(out["Devices"][0]["Sensors"][0]["Periodms"], 150);
}

TEST(NvidiaNstManifestCompose, StatedPeriodDoesNotNameASensorTheFileLacks)
{
    // an id missing from the file stays SensorId and Enabled only
    DeviceInfo gpu = gpuDevice();
    gpu.sensorIds = {99};
    gpu.sensorPeriods = {{99, 30000U}};
    nlohmann::json out;
    composeSensorManifest(staticManifest(), {gpu}, out);
    const nlohmann::json& row = out["Devices"][0]["Sensors"][0];
    EXPECT_EQ(row["SensorId"], 99);
    EXPECT_FALSE(row.contains("Periodms"));
}

TEST(NvidiaNstManifestCompose, PeriodsOfOneDeviceInSeveralObjects)
{
    // two objects of one DeviceUUIDv8: each states its own sensors; for a
    // sensor both state, the first stated period is served, and a 0 of
    // the first does not hide the period of the second
    nlohmann::json manifest = nlohmann::json::parse(R"({
      "Schemas": {"1": {"Sensors": {
          "1": {"Name": "a", "Periodms": 150},
          "2": {"Name": "b", "Periodms": 150},
          "3": {"Name": "c", "Periodms": 150}}}}})");
    DeviceInfo first = gpuDevice();
    first.sensorIds = {1, 2};
    first.sensorPeriods = {{1, 100U}, {2, 0U}};
    DeviceInfo second = gpuDevice();
    second.sensorIds = {2, 3};
    second.sensorPeriods = {{1, 700U}, {2, 249U}, {3, 30000U}};
    nlohmann::json out;
    composeSensorManifest(manifest, {first, second}, out);
    ASSERT_EQ(out["Devices"].size(), 1U);
    const nlohmann::json& sensors = out["Devices"][0]["Sensors"];
    ASSERT_EQ(sensors.size(), 3U);
    EXPECT_EQ(sensors[0]["Periodms"], 100);
    EXPECT_EQ(sensors[1]["Periodms"], 249);
    EXPECT_EQ(sensors[2]["Periodms"], 30000);
}

TEST(NvidiaNstManifestCompose, KnobTypeFromTheProducerIsServedUnchanged)
{
    // whatever string a producer publishes is the Type; nothing here maps
    // or checks it
    DeviceInfo d;
    d.uuid = "uuid";
    d.deviceId = "hw";
    d.knobs = {{"GPUPower", knobIndexOmitted},
               {"CPUPower", 1U},
               {"SomeLaterKnob", 2U}};
    nlohmann::json out;
    composeKnobManifest({d}, out);
    // by type and index within the device
    ASSERT_EQ(out["Knobs"].size(), 3U);
    EXPECT_EQ(out["Knobs"][0]["Type"], "CPUPower");
    EXPECT_EQ(out["Knobs"][0]["Index"], 1);
    EXPECT_EQ(out["Knobs"][1]["Type"], "GPUPower");
    EXPECT_EQ(out["Knobs"][2]["Type"], "SomeLaterKnob");

    // the order of the Knobs property does not change the body
    DeviceInfo reversed = d;
    std::ranges::reverse(reversed.knobs);
    nlohmann::json again;
    composeKnobManifest({reversed}, again);
    EXPECT_EQ(out.dump(), again.dump());
}

TEST(NvidiaNstManifestCompose, KnobBodyOmitsTheIndexWhenTheLocatorHasNone)
{
    nlohmann::json out;
    composeKnobManifest({gpuDevice(), cpuDevice()}, out);
    // by DeviceUUIDv8: the CPU ("0192-cpu") before the GPU ("0192-gpu")
    ASSERT_EQ(out["Knobs"].size(), 2U);
    EXPECT_EQ(out["Knobs"][0]["Type"], "CPUPower");
    EXPECT_EQ(out["Knobs"][0]["Index"], 0);
    EXPECT_EQ(out["Knobs"][0].size(), 4U);
    EXPECT_EQ(out["Knobs"][1]["Type"], "GPUPower");
    EXPECT_EQ(out["Knobs"][1]["DeviceUUIDv8"], "0192-gpu");
    EXPECT_EQ(out["Knobs"][1]["DeviceId"], "hw-gpu");
    EXPECT_FALSE(out["Knobs"][1].contains("Index"));
    EXPECT_EQ(out["Knobs"][1].size(), 3U);
}

TEST(NvidiaNstManifestCompose, KnobsOfOneDeviceInSeveralObjectsAreOneOrder)
{
    // two objects carry the knobs of the device "uuid-b"; a third object
    // is another device
    DeviceInfo first;
    first.uuid = "uuid-b";
    first.deviceId = "hw-b";
    first.knobs = {{"GPUPower", 1U}, {"CPUPower", 3U}};
    DeviceInfo second = first;
    second.knobs = {{"CPUPower", 2U}, {"GPUPower", 0U}};
    DeviceInfo other;
    other.uuid = "uuid-a";
    other.deviceId = "hw-a";
    other.knobs = {{"GPUPower", knobIndexOmitted}};

    nlohmann::json out;
    composeKnobManifest({first, other, second}, out);
    ASSERT_EQ(out["Knobs"].size(), 5U);
    EXPECT_EQ(out["Knobs"][0]["DeviceUUIDv8"], "uuid-a");
    const std::vector<std::pair<std::string, uint32_t>> expected = {
        {"CPUPower", 2U}, {"CPUPower", 3U}, {"GPUPower", 0U}, {"GPUPower", 1U}};
    for (size_t i = 0; i < expected.size(); ++i)
    {
        const nlohmann::json& knob = out["Knobs"][i + 1];
        EXPECT_EQ(knob["DeviceUUIDv8"], "uuid-b");
        EXPECT_EQ(knob["Type"], expected[i].first);
        EXPECT_EQ(knob["Index"], expected[i].second);
    }
    // neither the order of the objects nor of a Knobs property matters
    std::ranges::reverse(second.knobs);
    nlohmann::json again;
    composeKnobManifest({second, first, other}, again);
    EXPECT_EQ(out.dump(), again.dump());
}

TEST(NvidiaNstManifestStatic, AbsentFileIsAnEmptyObject)
{
    const nlohmann::json manifest =
        loadStaticManifest("/nonexistent/sensor-manifest.static.json");
    EXPECT_TRUE(manifest.is_object());
    EXPECT_TRUE(manifest.empty());
}

TEST(NvidiaNstManifestCollect, ObjectsOfEveryServiceAndPathFormOneList)
{
    // Each producer publishes its devices on its own service; the mapper
    // answer is taken as it comes.
    const dbus::utility::MapperGetSubTreeResponse subtree = {
        {"/xyz/openbmc_project/telemetry/nst/devices/0192_gpu",
         {{"xyz.openbmc_project.NSM", {"com.nvidia.Telemetry.Nst.Device"}}}},
        {"/xyz/openbmc_project/telemetry/nst/devices/0192_cpu",
         {{"xyz.openbmc_project.PLDM", {"com.nvidia.Telemetry.Nst.Device"}}}},
        // one path two services both serve: one entry per owner
        {"/xyz/openbmc_project/telemetry/nst/devices/0192_shared",
         {{"xyz.openbmc_project.NSM", {"com.nvidia.Telemetry.Nst.Device"}},
          {"xyz.openbmc_project.PLDM", {"com.nvidia.Telemetry.Nst.Device"}}}},
    };
    const std::vector<DeviceInfo> devices = deviceObjectsOf(subtree);
    ASSERT_EQ(devices.size(), 4U);
    EXPECT_EQ(devices[0].service, "xyz.openbmc_project.NSM");
    EXPECT_EQ(devices[0].path,
              "/xyz/openbmc_project/telemetry/nst/devices/0192_gpu");
    EXPECT_EQ(devices[1].service, "xyz.openbmc_project.PLDM");
    EXPECT_EQ(devices[1].path,
              "/xyz/openbmc_project/telemetry/nst/devices/0192_cpu");
    EXPECT_EQ(devices[2].service, "xyz.openbmc_project.NSM");
    EXPECT_EQ(devices[3].service, "xyz.openbmc_project.PLDM");
    EXPECT_EQ(devices[2].path, devices[3].path);
    // nothing is read yet
    EXPECT_TRUE(devices[0].uuid.empty());
    EXPECT_TRUE(devices[0].sensorIds.empty());

    EXPECT_TRUE(deviceObjectsOf({}).empty());
}

TEST(NvidiaNstManifestCollect, UnpackReadsTheSixDeviceProperties)
{
    const dbus::utility::DBusPropertiesMap properties = {
        {"SchemaId", uint32_t{1}},
        {"DeviceUUIDv8", std::string("0192-gpu")},
        {"DeviceId", std::string("hw-gpu")},
        {"SensorIds", std::vector<int32_t>{1, 2}},
        {"SensorPeriods", std::vector<PeriodTuple>{{1, 150U}, {2, 30000U}}},
        {"Knobs", std::vector<KnobTuple>{{"GPUPower", knobIndexOmitted}}},
        // a property the interface does not define is ignored
        {"Other", std::string("x")},
    };
    DeviceInfo d;
    EXPECT_TRUE(unpackDevice(properties, d));
    EXPECT_EQ(d.schemaId, 1U);
    EXPECT_EQ(d.uuid, "0192-gpu");
    EXPECT_EQ(d.deviceId, "hw-gpu");
    EXPECT_EQ(d.sensorIds, (std::vector<int32_t>{1, 2}));
    EXPECT_EQ(d.sensorPeriods,
              (std::vector<PeriodTuple>{{1, 150U}, {2, 30000U}}));
    ASSERT_EQ(d.knobs.size(), 1U);
    EXPECT_EQ(std::get<0>(d.knobs[0]), "GPUPower");
    EXPECT_EQ(std::get<1>(d.knobs[0]), knobIndexOmitted);
}

TEST(NvidiaNstManifestCollect, UnpackRefusesOtherTypes)
{
    const dbus::utility::DBusPropertiesMap properties = {
        {"SchemaId", std::string("1")},
        {"DeviceUUIDv8", uint32_t{7}},
        {"DeviceId", uint32_t{7}},
        {"SensorIds", std::vector<uint32_t>{1}},
        {"SensorPeriods", std::vector<int32_t>{1}},
        {"Knobs", std::vector<std::string>{"GPUPower"}},
    };
    DeviceInfo d;
    EXPECT_FALSE(unpackDevice(properties, d));
    EXPECT_EQ(d.schemaId, 0U);
    EXPECT_TRUE(d.uuid.empty());
    EXPECT_TRUE(d.deviceId.empty());
    EXPECT_TRUE(d.sensorIds.empty());
    EXPECT_TRUE(d.sensorPeriods.empty());
    EXPECT_TRUE(d.knobs.empty());

    // one property of another type is enough, whichever of the six it is
    const std::vector<dbus::utility::DBusPropertiesMap> single = {
        {{"SchemaId", std::string("1")}},
        {{"DeviceUUIDv8", uint32_t{7}}},
        {{"DeviceId", uint32_t{7}}},
        {{"SensorIds", std::vector<uint32_t>{1}}},
        {{"SensorPeriods", std::vector<KnobTuple>{{"GPUPower", 1U}}}},
        {{"Knobs", std::vector<std::string>{"GPUPower"}}},
    };
    for (const dbus::utility::DBusPropertiesMap& wrong : single)
    {
        DeviceInfo one;
        EXPECT_FALSE(unpackDevice(wrong, one)) << wrong[0].first;
    }
    DeviceInfo mixed;
    EXPECT_FALSE(unpackDevice(
        {{"SchemaId", uint32_t{1}}, {"DeviceUUIDv8", uint32_t{7}}}, mixed));
    // a property that is not there is not an error
    DeviceInfo absent;
    EXPECT_TRUE(unpackDevice({{"SchemaId", uint32_t{1}}}, absent));
    EXPECT_EQ(absent.schemaId, 1U);
    EXPECT_TRUE(absent.uuid.empty());
}

TEST(NvidiaNstManifestCollect, BodiesDoNotDependOnServiceOrPath)
{
    // as one service publishes them, cpu first
    std::vector<DeviceInfo> oneService = {cpuDevice(), gpuDevice()};
    for (DeviceInfo& d : oneService)
    {
        d.service = "xyz.openbmc_project.NSM";
        d.path = "/xyz/openbmc_project/telemetry/nst/devices/" + d.uuid;
    }
    // as two producers publish them, gpu first
    std::vector<DeviceInfo> twoServices = {gpuDevice(), cpuDevice()};
    twoServices[0].service = "xyz.openbmc_project.NSM";
    twoServices[0].path = "/xyz/openbmc_project/telemetry/nst/devices/a";
    twoServices[1].service = "xyz.openbmc_project.PLDM";
    twoServices[1].path = "/xyz/openbmc_project/telemetry/nst/devices/b";

    nlohmann::json sensorsA;
    nlohmann::json sensorsB;
    composeManifest(Kind::Sensor, "BMC_0", staticManifest(), oneService,
                    sensorsA);
    composeManifest(Kind::Sensor, "BMC_0", staticManifest(), twoServices,
                    sensorsB);
    ASSERT_EQ(oneService.size(), 2U);
    EXPECT_EQ(oneService[0].uuid, "0192-cpu"); // by DeviceUUIDv8
    EXPECT_EQ(twoServices[0].uuid, "0192-cpu");
    EXPECT_EQ(sensorsA, sensorsB);
    ASSERT_EQ(sensorsB["Devices"].size(), 2U);
    EXPECT_EQ(sensorsB["DeviceSchemas"][1]["Name"], "cpu");
    EXPECT_EQ(sensorsB["Devices"][0]["Id"], "0192-cpu");
    EXPECT_EQ(sensorsB["Devices"][0]["Sensors"][0]["Name"], "tdp");

    nlohmann::json knobsA;
    nlohmann::json knobsB;
    composeManifest(Kind::Knob, "BMC_0", staticManifest(), oneService, knobsA);
    composeManifest(Kind::Knob, "BMC_0", staticManifest(), twoServices, knobsB);
    EXPECT_EQ(knobsA, knobsB);
    ASSERT_EQ(knobsB["Knobs"].size(), 2U);
    EXPECT_EQ(knobsB["Knobs"][0]["Type"], "CPUPower");
    EXPECT_EQ(knobsB["Knobs"][1]["Type"], "GPUPower");
    // neither body names a service or a path
    EXPECT_EQ(sensorsB.dump().find("xyz.openbmc_project"), std::string::npos);
    EXPECT_EQ(knobsB.dump().find("xyz.openbmc_project"), std::string::npos);
}

TEST(NvidiaNstManifestCollect, ObjectsWithoutADeviceUuidAreLeftOut)
{
    // two objects that have not published their DeviceUUIDv8 next to a
    // device that has
    DeviceInfo pending = cpuDevice();
    pending.uuid.clear();
    pending.service = "xyz.openbmc_project.PLDM";
    pending.path = "/xyz/openbmc_project/telemetry/nst/devices/pending";
    DeviceInfo alsoPending = pending;
    alsoPending.path = "/xyz/openbmc_project/telemetry/nst/devices/other";

    std::vector<DeviceInfo> devices = {pending, gpuDevice(), alsoPending};
    nlohmann::json sensors;
    composeManifest(Kind::Sensor, "HGX_BMC_0", staticManifest(), devices,
                    sensors);
    ASSERT_EQ(devices.size(), 1U);
    ASSERT_EQ(sensors["Devices"].size(), 1U);
    EXPECT_EQ(sensors["Devices"][0]["Id"], "0192-gpu");
    // the schema only the left-out objects name is not listed either
    ASSERT_EQ(sensors["DeviceSchemas"].size(), 1U);
    EXPECT_EQ(sensors["DeviceSchemas"][0]["Id"], "1");

    devices = {pending, gpuDevice(), alsoPending};
    nlohmann::json knobs;
    composeManifest(Kind::Knob, "HGX_BMC_0", staticManifest(), devices, knobs);
    ASSERT_EQ(knobs["Knobs"].size(), 1U);
    EXPECT_EQ(knobs["Knobs"][0]["DeviceUUIDv8"], "0192-gpu");

    // only such objects: both views are empty, not an error
    devices = {pending, alsoPending};
    nlohmann::json none;
    composeManifest(Kind::Knob, "HGX_BMC_0", staticManifest(), devices, none);
    EXPECT_TRUE(none["Knobs"].empty());
}

TEST(NvidiaNstManifestCollect, ResourceMembersOfBothViews)
{
    std::vector<DeviceInfo> devices = {gpuDevice()};
    nlohmann::json sensors;
    composeManifest(Kind::Sensor, "HGX_BMC_0", staticManifest(), devices,
                    sensors);
    EXPECT_EQ(sensors["@odata.type"], "#NvidiaNST.v1_0_0.SensorManifest");
    EXPECT_EQ(sensors["@odata.id"],
              "/redfish/v1/Managers/HGX_BMC_0/Oem/Nvidia/NST/SensorManifest");
    EXPECT_EQ(sensors["Id"], "SensorManifest");
    EXPECT_EQ(sensors["Name"], "NST sensor manifest");
    // the four resource members and the three of the specification
    EXPECT_EQ(sensors.size(), 7U);
    EXPECT_FALSE(sensors.contains("Knobs"));

    nlohmann::json knobs;
    composeManifest(Kind::Knob, "HGX_BMC_0", staticManifest(), devices, knobs);
    EXPECT_EQ(knobs["@odata.type"], "#NvidiaNST.v1_0_0.KnobManifest");
    EXPECT_EQ(knobs["@odata.id"],
              "/redfish/v1/Managers/HGX_BMC_0/Oem/Nvidia/NST/KnobManifest");
    EXPECT_EQ(knobs["Id"], "KnobManifest");
    EXPECT_EQ(knobs["Name"], "NST knob manifest");
    EXPECT_EQ(knobs.size(), 5U);
    EXPECT_FALSE(knobs.contains("Devices"));
}

/** One knob-view GET in flight (the knob view reads no file). */
std::shared_ptr<Collect> knobCollect()
{
    auto c = std::make_shared<Collect>();
    c->asyncResp = std::make_shared<bmcweb::AsyncResp>();
    c->managerId = "HGX_BMC_0";
    c->kind = Kind::Knob;
    return c;
}

void expectEmptyKnobView(const crow::Response& res)
{
    EXPECT_EQ(res.result(), boost::beast::http::status::ok);
    EXPECT_FALSE(res.jsonValue.contains("error"));
    ASSERT_TRUE(res.jsonValue.contains("Knobs"));
    EXPECT_TRUE(res.jsonValue["Knobs"].is_array());
    EXPECT_TRUE(res.jsonValue["Knobs"].empty());
    EXPECT_EQ(res.jsonValue["Id"], "KnobManifest");
}

void expectInternalErrorWithoutAView(const crow::Response& res)
{
    EXPECT_EQ(res.result(), boost::beast::http::status::internal_server_error);
    EXPECT_TRUE(res.jsonValue.contains("error"));
    EXPECT_FALSE(res.jsonValue.contains("Knobs"));
    EXPECT_FALSE(res.jsonValue.contains("Id"));
}

TEST(NvidiaNstManifestLookup, NoDeviceObjectIsAnEmptyView)
{
    // the mapper answered "not found" (reported as EBADR by the lookup)
    const boost::system::error_code notFound(
        boost::system::linux_error::bad_request_descriptor,
        boost::system::system_category());
    std::shared_ptr<Collect> absent = knobCollect();
    afterDeviceSubTree(absent, notFound, {});
    expectEmptyKnobView(absent->asyncResp->res);

    // the mapper answered without an error and without an object
    std::shared_ptr<Collect> none = knobCollect();
    afterDeviceSubTree(none, boost::system::error_code(), {});
    expectEmptyKnobView(none->asyncResp->res);
}

TEST(NvidiaNstManifestLookup, AnyOtherLookupFailureIs500)
{
    // EIO is what sd-bus reports for every error name it does not know, so
    // it is not "no devices"
    for (boost::system::errc::errc_t failure :
         {boost::system::errc::io_error, boost::system::errc::permission_denied,
          boost::system::errc::host_unreachable,
          boost::system::errc::timed_out})
    {
        std::shared_ptr<Collect> c = knobCollect();
        afterDeviceSubTree(c, boost::system::errc::make_error_code(failure),
                           {});
        expectInternalErrorWithoutAView(c->asyncResp->res);
    }
}

TEST(NvidiaNstManifestLookup, DevicePropertyOfAnotherTypeIs500)
{
    std::shared_ptr<Collect> c = knobCollect();
    for (const char* path : {"/a", "/b"})
    {
        DeviceInfo d;
        d.service = "xyz.openbmc_project.NSM";
        d.path = path;
        c->devices.push_back(std::move(d));
    }
    c->pending = c->devices.size();

    afterDeviceProperties(c, 0, boost::system::error_code(),
                          {{"SchemaId", std::string("1")}});
    expectInternalErrorWithoutAView(c->asyncResp->res);

    // the reply of the other object, although well formed, does not turn
    // the failed GET into a view
    afterDeviceProperties(
        c, 1, boost::system::error_code(),
        {{"SchemaId", uint32_t{1}},
         {"DeviceUUIDv8", std::string("0192-gpu")},
         {"Knobs", std::vector<KnobTuple>{{"GPUPower", knobIndexOmitted}}}});
    expectInternalErrorWithoutAView(c->asyncResp->res);
}

TEST(NvidiaNstManifestLookup, DeviceReadFailureIs500)
{
    std::shared_ptr<Collect> c = knobCollect();
    DeviceInfo d;
    d.service = "xyz.openbmc_project.NSM";
    d.path = "/a";
    c->devices.push_back(std::move(d));
    c->pending = 1;
    afterDeviceProperties(
        c, 0,
        boost::system::errc::make_error_code(boost::system::errc::io_error),
        {});
    expectInternalErrorWithoutAView(c->asyncResp->res);
}

TEST(NvidiaNstManifestLookup, DevicePropertiesOfTheDefinedTypesAreServed)
{
    std::shared_ptr<Collect> c = knobCollect();
    DeviceInfo d;
    d.service = "xyz.openbmc_project.NSM";
    d.path = "/a";
    c->devices.push_back(std::move(d));
    c->pending = 1;
    afterDeviceProperties(
        c, 0, boost::system::error_code(),
        {{"SchemaId", uint32_t{1}},
         {"DeviceUUIDv8", std::string("0192-gpu")},
         {"Knobs", std::vector<KnobTuple>{{"GPUPower", knobIndexOmitted}}}});
    const crow::Response& res = c->asyncResp->res;
    EXPECT_EQ(res.result(), boost::beast::http::status::ok);
    ASSERT_TRUE(res.jsonValue.contains("Knobs"));
    ASSERT_EQ(res.jsonValue["Knobs"].size(), 1U);
    EXPECT_EQ(res.jsonValue["Knobs"][0]["Type"], "GPUPower");
}

} // namespace
} // namespace redfish::nvidia_nst_manifest
