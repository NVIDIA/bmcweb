// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright OpenBMC Authors
#include "bmcweb_config.h"

#include "async_resp.hpp"
#include "error_messages.hpp"
#include "http_request.hpp"
#include "http_response.hpp"
#include "redfish_aggregator.hpp"
#include "utils/query_param.hpp"
#include "utils/redfish_aggregator_utils.hpp"

#include <boost/beast/http/field.hpp>
#include <boost/beast/http/status.hpp>
#include <boost/beast/http/verb.hpp>
#include <boost/system/result.hpp>
#include <boost/url/parse.hpp>
#include <boost/url/url.hpp>
#include <boost/url/url_view.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

namespace redfish
{
namespace
{

TEST(IsPropertyUri, SupportedPropertyReturnsTrue)
{
    EXPECT_TRUE(isPropertyUri("@Redfish.ActionInfo"));
    EXPECT_TRUE(isPropertyUri("@odata.id"));
    EXPECT_TRUE(isPropertyUri("Image"));
    EXPECT_TRUE(isPropertyUri("MetricProperty"));
    EXPECT_TRUE(isPropertyUri("TaskMonitor"));
    EXPECT_TRUE(isPropertyUri("target"));
}

TEST(IsPropertyUri, CaseInsensitiveURIReturnsTrue)
{
    EXPECT_TRUE(isPropertyUri("AdditionalDataURI"));
    EXPECT_TRUE(isPropertyUri("DataSourceUri"));
    EXPECT_TRUE(isPropertyUri("uri"));
    EXPECT_TRUE(isPropertyUri("URI"));
}

TEST(IsPropertyUri, SpeificallyIgnoredPropertyReturnsFalse)
{
    EXPECT_FALSE(isPropertyUri("@odata.context"));
    EXPECT_FALSE(isPropertyUri("Destination"));
    EXPECT_FALSE(isPropertyUri("HostName"));
    EXPECT_FALSE(isPropertyUri("OriginOfCondition"));
}

TEST(IsPropertyUri, UnsupportedPropertyReturnsFalse)
{
    EXPECT_FALSE(isPropertyUri("Name"));
    EXPECT_FALSE(isPropertyUri("Health"));
    EXPECT_FALSE(isPropertyUri("Id"));
}

TEST(addPrefixToItem, ValidURIs)
{
    nlohmann::json jsonRequest;
    constexpr std::array validRoots{
        "Cables",
        "Chassis",
        "Fabrics",
        "PowerEquipment/FloorPDUs",
        "Systems",
        "TaskService/Tasks",
        "TaskService/TaskMonitors",
        "TelemetryService/LogService/Entries",
        "UpdateService/SoftwareInventory"};

    // We're only testing prefix fixing so it's alright that some of the
    // resulting URIs will not actually be possible as defined by the schema
    constexpr std::array validIDs{
        "1",
        "1/",
        "Test",
        "Test/",
        "Extra_Test",
        "Extra_Test/",
        "Extra_Test/Sensors",
        "Extra_Test/Sensors/",
        "Extra_Test/Sensors/power_sensor",
        "Extra_Test/Sensors/power_sensor/"};

    // Construct URIs which should have prefix fixing applied
    for (const auto& root : validRoots)
    {
        for (const auto& id : validIDs)
        {
            std::string initial("/redfish/v1/" + std::string(root) + "/");
            std::string correct(initial + "asdfjkl_" + std::string(id));
            initial += id;
            jsonRequest["@odata.id"] = initial;
            addPrefixToItem(jsonRequest["@odata.id"], "asdfjkl");
            EXPECT_EQ(jsonRequest["@odata.id"], correct);
        }
    }
}

TEST(addPrefixToItem, UnsupportedURIs)
{
    nlohmann::json jsonRequest;
    constexpr std::array invalidRoots{
        "FakeCollection",           "JsonSchemas",
        "PowerEquipment",           "TaskService",
        "TelemetryService/Entries", "UpdateService"};

    constexpr std::array validIDs{
        "1",
        "1/",
        "Test",
        "Test/",
        "Extra_Test",
        "Extra_Test/",
        "Extra_Test/Sensors",
        "Extra_Test/Sensors/",
        "Extra_Test/Sensors/power_sensor",
        "Extra_Test/Sensors/power_sensor/"};

    // Construct URIs which should NOT have prefix fixing applied
    for (const auto& root : invalidRoots)
    {
        for (const auto& id : validIDs)
        {
            std::string initial("/redfish/v1/" + std::string(root) + "/");
            initial += id;
            jsonRequest["@odata.id"] = initial;
            addPrefixToItem(jsonRequest["@odata.id"], "asdfjkl");
            EXPECT_EQ(jsonRequest["@odata.id"], initial);
        }
    }
}

TEST(addPrefixToItem, TopLevelCollections)
{
    nlohmann::json jsonRequest;
    constexpr std::array validRoots{
        "Cables",
        "Chassis/",
        "Fabrics",
        "JsonSchemas",
        "PowerEquipment/FloorPDUs",
        "Systems",
        "TaskService/Tasks",
        "TelemetryService/LogService/Entries",
        "TelemetryService/LogService/Entries/",
        "UpdateService/SoftwareInventory/"};

    // Construct URIs for top level collections.  Prefixes should NOT be
    // applied to any of the URIs
    for (const auto& root : validRoots)
    {
        std::string initial("/redfish/v1/" + std::string(root));
        jsonRequest["@odata.id"] = initial;
        addPrefixToItem(jsonRequest["@odata.id"], "prefix");
        EXPECT_EQ(jsonRequest["@odata.id"], initial);
    }
}

TEST(addPrefixes, ParseJsonObject)
{
    nlohmann::json parameter;
    parameter["Name"] = "/redfish/v1/Chassis/fakeName";
    parameter["@odata.id"] = "/redfish/v1/Chassis/fakeChassis";

    addPrefixes(parameter, "abcd");
    EXPECT_EQ(parameter["Name"], "/redfish/v1/Chassis/fakeName");
    EXPECT_EQ(parameter["@odata.id"], "/redfish/v1/Chassis/abcd_fakeChassis");
}

TEST(addPrefixes, ParseJsonArray)
{
    nlohmann::json array = R"(
    {
      "Conditions": [
        {
          "Message": "This is a test",
          "@odata.id": "/redfish/v1/Chassis/TestChassis"
        },
        {
          "Message": "This is also a test",
          "@odata.id": "/redfish/v1/Chassis/TestChassis2"
        }
      ]
    }
    )"_json;

    addPrefixes(array, "5B42");
    EXPECT_EQ(array["Conditions"][0]["@odata.id"],
              "/redfish/v1/Chassis/5B42_TestChassis");
    EXPECT_EQ(array["Conditions"][1]["@odata.id"],
              "/redfish/v1/Chassis/5B42_TestChassis2");
}

TEST(addPrefixes, ParseJsonObjectNestedArray)
{
    nlohmann::json objWithArray = R"(
    {
      "Status": {
        "Conditions": [
          {
            "Message": "This is a test",
            "MessageId": "Test",
            "OriginOfCondition": {
              "@odata.id": "/redfish/v1/Chassis/TestChassis"
            },
            "Severity": "Critical"
          }
        ],
        "Health": "Critical",
        "State": "Enabled"
      }
    }
    )"_json;

    addPrefixes(objWithArray, "5B42");
    nlohmann::json& array = objWithArray["Status"]["Conditions"];
    EXPECT_EQ(array[0]["OriginOfCondition"]["@odata.id"],
              "/redfish/v1/Chassis/5B42_TestChassis");
}

TEST(addPrefixes, FixHttpTaskMonitor)
{
    // Previously bmcweb hosted task monitors incorrectly.
    // It has been corrected in the next test, but ensure that the "old"
    // way still produces the correct result.
    nlohmann::json taskResp = R"(
    {
      "TaskMonitor": "/redfish/v1/TaskService/Tasks/0/Monitor"
    }
    )"_json;

    addPrefixes(taskResp, "5B247A");
    EXPECT_EQ(taskResp["TaskMonitor"],
              "/redfish/v1/TaskService/Tasks/5B247A_0/Monitor");
}

TEST(addPrefixes, FixHttpHeadersInResponseBody)
{
    nlohmann::json taskResp = R"(
    {
      "@odata.id": "/redfish/v1/TaskService/Tasks/0",
      "Name": "Task 0",
      "Payload": {
        "HttpHeaders": [
          "User-Agent: curl/7.87.0",
          "Accept: */*",
          "Host: 127.127.12.7",
          "Content-Length: 33",
          "Location: /redfish/v1/Managers/bmc/LogServices/Dump/Entries/0"
        ]
      },
      "PercentComplete": 100,
      "TaskMonitor": "/redfish/v1/TaskService/TaskMonitors/0",
      "TaskState": "Completed",
      "TaskStatus": "OK"
    }
    )"_json;
    // NOLINTNEXTLINE(misc-include-cleaner)
    std::string prefix(BMCWEB_REDFISH_AGGREGATION_PREFIX);
    addPrefixes(taskResp, prefix);
    EXPECT_EQ(taskResp["@odata.id"],
              "/redfish/v1/TaskService/Tasks/" + prefix + "_0");
    EXPECT_EQ(taskResp["TaskMonitor"],
              "/redfish/v1/TaskService/TaskMonitors/" + prefix + "_0");
    nlohmann::json& httpHeaders = taskResp["Payload"]["HttpHeaders"];
    EXPECT_EQ(httpHeaders[4], "Location: /redfish/v1/Managers/" + prefix +
                                  "_bmc/LogServices/Dump/Entries/0");
}

// Attempts to perform prefix fixing on a response with response code "result".
// Fixing should always occur
void assertProcessResponse(unsigned result)
{
    nlohmann::json jsonResp;
    jsonResp["@odata.id"] = "/redfish/v1/Chassis/TestChassis";
    jsonResp["Name"] = "Test";

    crow::Response resp;
    resp.write(
        jsonResp.dump(2, ' ', true, nlohmann::json::error_handler_t::replace));
    resp.addHeader("Content-Type", "application/json");
    resp.addHeader("Allow", "GET");
    resp.addHeader("Location", "/redfish/v1/Chassis/TestChassis");
    resp.addHeader("Link", "</redfish/v1/Test.json>; rel=describedby");
    resp.addHeader("Retry-After", "120");
    resp.result(result);

    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    RedfishAggregator::processResponse("prefix", asyncResp, resp);

    EXPECT_EQ(asyncResp->res.getHeaderValue("Content-Type"),
              "application/json");
    EXPECT_EQ(asyncResp->res.getHeaderValue("Allow"), "GET");
    EXPECT_EQ(asyncResp->res.getHeaderValue("Location"),
              "/redfish/v1/Chassis/prefix_TestChassis");
    EXPECT_EQ(asyncResp->res.getHeaderValue("Link"), "");
    EXPECT_EQ(asyncResp->res.getHeaderValue("Retry-After"), "120");

    EXPECT_EQ(asyncResp->res.jsonValue["Name"], "Test");
    EXPECT_EQ(asyncResp->res.jsonValue["@odata.id"],
              "/redfish/v1/Chassis/prefix_TestChassis");
    EXPECT_EQ(asyncResp->res.resultInt(), result);
}

TEST(processResponse, validResponseCodes)
{
    assertProcessResponse(100);
    assertProcessResponse(200);
    assertProcessResponse(204);
    assertProcessResponse(300);
    assertProcessResponse(404);
    assertProcessResponse(405);
    assertProcessResponse(500);
    assertProcessResponse(507);
}

TEST(processResponse, preserveHeaders)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    asyncResp->res.addHeader("OData-Version", "4.0");
    asyncResp->res.result(boost::beast::http::status::ok);

    crow::Response resp;
    resp.addHeader("OData-Version", "3.0");
    resp.addHeader(boost::beast::http::field::location,
                   "/redfish/v1/Chassis/Test");
    resp.result(boost::beast::http::status::too_many_requests); // 429

    RedfishAggregator::processResponse("prefix", asyncResp, resp);
    EXPECT_EQ(asyncResp->res.resultInt(), 429);
    EXPECT_EQ(asyncResp->res.getHeaderValue("OData-Version"), "4.0");
    EXPECT_EQ(asyncResp->res.getHeaderValue("Location"), "");

    asyncResp->res.result(boost::beast::http::status::ok);
    resp.result(boost::beast::http::status::bad_gateway); // 502

    RedfishAggregator::processResponse("prefix", asyncResp, resp);
    EXPECT_EQ(asyncResp->res.resultInt(), 502);
    EXPECT_EQ(asyncResp->res.getHeaderValue("OData-Version"), "4.0");
    EXPECT_EQ(asyncResp->res.getHeaderValue("Location"), "");
}

// Helper function to correctly populate a ComputerSystem collection response
void populateCollectionResponse(crow::Response& resp)
{
    nlohmann::json jsonResp = R"(
    {
      "@odata.id": "/redfish/v1/Systems",
      "@odata.type": "#ComputerSystemCollection.ComputerSystemCollection",
      "Members": [
        {
          "@odata.id": "/redfish/v1/Systems/system"
        }
      ],
      "Members@odata.count": 1,
      "Name": "Computer System Collection"
    }
    )"_json;

    resp.clear();
    // resp.body() =
    //     jsonResp.dump(2, ' ', true,
    //     nlohmann::json::error_handler_t::replace);
    resp.jsonValue = std::move(jsonResp);
    resp.addHeader("OData-Version", "4.0");
    resp.addHeader("Content-Type", "application/json");
    resp.result(boost::beast::http::status::ok);
}

void populateCollectionNotFound(crow::Response& resp)
{
    resp.clear();
    resp.addHeader("OData-Version", "4.0");
    resp.result(boost::beast::http::status::not_found);
}

// Used with the above functions to convert the response to appear like it's
// from a satellite which will not have a json component
void convertToSat(crow::Response& resp)
{
    resp.write(resp.jsonValue.dump(2, ' ', true,
                                   nlohmann::json::error_handler_t::replace));
    resp.jsonValue.clear();
}

TEST(processCollectionResponse, localOnly)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    crow::Response resp;
    populateCollectionResponse(asyncResp->res);
    populateCollectionNotFound(resp);

    RedfishAggregator::processCollectionResponse("prefix", asyncResp, resp);
    EXPECT_EQ(asyncResp->res.getHeaderValue("OData-Version"), "4.0");
    EXPECT_EQ(asyncResp->res.resultInt(), 200);
    EXPECT_EQ(asyncResp->res.getHeaderValue("Content-Type"),
              "application/json");
    EXPECT_EQ(asyncResp->res.jsonValue["Members@odata.count"], 1);
    const nlohmann::json::array_t* arr =
        asyncResp->res.jsonValue["Members"]
            .get_ptr<const nlohmann::json::array_t*>();
    for (const auto& member : *arr)
    {
        // There should only be one member
        EXPECT_EQ(member["@odata.id"], "/redfish/v1/Systems/system");
    }
}

TEST(processCollectionResponse, satelliteOnly)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    crow::Response resp;
    populateCollectionNotFound(asyncResp->res);
    populateCollectionResponse(resp);
    convertToSat(resp);

    RedfishAggregator::processCollectionResponse("prefix", asyncResp, resp);
    EXPECT_EQ(asyncResp->res.getHeaderValue("OData-Version"), "4.0");
    EXPECT_EQ(asyncResp->res.resultInt(), 200);
    EXPECT_EQ(asyncResp->res.getHeaderValue("Content-Type"),
              "application/json");
    EXPECT_EQ(asyncResp->res.jsonValue["Members@odata.count"], 1);
    const nlohmann::json::array_t* arr =
        asyncResp->res.jsonValue["Members"]
            .get_ptr<const nlohmann::json::array_t*>();
    for (const auto& member : *arr)
    {
        // There should only be one member
        EXPECT_EQ(member["@odata.id"], "/redfish/v1/Systems/prefix_system");
    }
}

TEST(processCollectionResponse, bothExist)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    crow::Response resp;
    populateCollectionResponse(asyncResp->res);
    populateCollectionResponse(resp);
    convertToSat(resp);

    RedfishAggregator::processCollectionResponse("prefix", asyncResp, resp);
    EXPECT_EQ(asyncResp->res.getHeaderValue("OData-Version"), "4.0");
    EXPECT_EQ(asyncResp->res.resultInt(), 200);
    EXPECT_EQ(asyncResp->res.getHeaderValue("Content-Type"),
              "application/json");
    EXPECT_EQ(asyncResp->res.jsonValue["Members@odata.count"], 2);

    bool foundLocal = false;
    bool foundSat = false;
    const nlohmann::json::array_t* arr =
        asyncResp->res.jsonValue["Members"]
            .get_ptr<const nlohmann::json::array_t*>();
    for (const auto& member : *arr)
    {
        if (member["@odata.id"] == "/redfish/v1/Systems/system")
        {
            foundLocal = true;
        }
        else if (member["@odata.id"] == "/redfish/v1/Systems/prefix_system")
        {
            foundSat = true;
        }
    }
    EXPECT_TRUE(foundLocal);
    EXPECT_TRUE(foundSat);
}

TEST(processCollectionResponse, satelliteWrongContentHeader)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    crow::Response resp;
    populateCollectionResponse(asyncResp->res);
    populateCollectionResponse(resp);
    convertToSat(resp);

    // Ignore the satellite even though otherwise valid
    resp.clearHeader(boost::beast::http::field::content_type);

    RedfishAggregator::processCollectionResponse("prefix", asyncResp, resp);
    EXPECT_EQ(asyncResp->res.getHeaderValue("OData-Version"), "4.0");
    EXPECT_EQ(asyncResp->res.resultInt(), 200);
    EXPECT_EQ(asyncResp->res.getHeaderValue("Content-Type"),
              "application/json");
    EXPECT_EQ(asyncResp->res.jsonValue["Members@odata.count"], 1);
    const nlohmann::json::array_t* arr =
        asyncResp->res.jsonValue["Members"]
            .get_ptr<const nlohmann::json::array_t*>();
    for (const auto& member : *arr)
    {
        EXPECT_EQ(member["@odata.id"], "/redfish/v1/Systems/system");
    }
}

TEST(processCollectionResponse, neitherExist)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    crow::Response resp;
    populateCollectionNotFound(asyncResp->res);
    populateCollectionNotFound(resp);
    convertToSat(resp);

    RedfishAggregator::processCollectionResponse("prefix", asyncResp, resp);
    EXPECT_EQ(asyncResp->res.getHeaderValue("OData-Version"), "4.0");
    EXPECT_EQ(asyncResp->res.resultInt(), 404);
    EXPECT_EQ(asyncResp->res.getHeaderValue("Content-Type"), "");
}

TEST(processCollectionResponse, preserveHeaders)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    crow::Response resp;
    populateCollectionNotFound(asyncResp->res);
    populateCollectionResponse(resp);
    convertToSat(resp);

    resp.addHeader("OData-Version", "3.0");
    resp.addHeader(boost::beast::http::field::location,
                   "/redfish/v1/Chassis/Test");

    // We skip processing collection responses that have a 429 or 502 code
    resp.result(boost::beast::http::status::too_many_requests); // 429
    RedfishAggregator::processCollectionResponse("prefix", asyncResp, resp);
    EXPECT_EQ(asyncResp->res.resultInt(), 404);
    EXPECT_EQ(asyncResp->res.getHeaderValue("OData-Version"), "4.0");
    EXPECT_EQ(asyncResp->res.getHeaderValue("Location"), "");

    resp.result(boost::beast::http::status::bad_gateway); // 502
    RedfishAggregator::processCollectionResponse("prefix", asyncResp, resp);
    EXPECT_EQ(asyncResp->res.resultInt(), 404);
    EXPECT_EQ(asyncResp->res.getHeaderValue("OData-Version"), "4.0");
    EXPECT_EQ(asyncResp->res.getHeaderValue("Location"), "");
}

TEST(filterSatelliteCollectionParams, RemovesOnlyTopAndSkip)
{
    boost::urls::url url(
        "/redfish/v1/UpdateService/FirmwareInventory?$top=10&$skip=50&only&$select=Id&Custom=1");
    filterSatelliteCollectionParams(url);
    EXPECT_EQ(url.path(), "/redfish/v1/UpdateService/FirmwareInventory");
    EXPECT_FALSE(url.params().contains("$top"));
    EXPECT_FALSE(url.params().contains("$skip"));
    EXPECT_FALSE(url.params().contains("only"));
    EXPECT_TRUE(url.params().contains("$select"));
    EXPECT_TRUE(url.params().contains("Custom"));
    EXPECT_EQ(url.params().size(), 2U);
}

void populateFirmwareInventory(crow::Response& resp, std::string_view name,
                               size_t count)
{
    nlohmann::json::array_t members;
    for (size_t i = 0; i < count; i++)
    {
        nlohmann::json::object_t member;
        member["@odata.id"] = std::format(
            "/redfish/v1/UpdateService/FirmwareInventory/{}_{}", name, i);
        members.emplace_back(std::move(member));
    }

    resp.clear();
    resp.jsonValue["@odata.id"] = "/redfish/v1/UpdateService/FirmwareInventory";
    resp.jsonValue["@odata.type"] =
        "#SoftwareInventoryCollection.SoftwareInventoryCollection";
    resp.jsonValue["Members"] = std::move(members);
    resp.jsonValue["Members@odata.count"] = count;
    resp.addHeader("OData-Version", "4.0");
    resp.addHeader("Content-Type", "application/json");
    resp.result(boost::beast::http::status::ok);
}

// One GET through the aggregator: the satellite gets the filtered query and
// applies its own $top and $skip, the responses are merged, then the
// aggregator applies the client's $top and $skip to the merged collection.
// Returns the collection the client sees.
nlohmann::json getMergedFirmwareInventory(std::string_view target,
                                          size_t localCount, size_t satCount)
{
    boost::system::result<boost::urls::url_view> parsed =
        boost::urls::parse_relative_ref(target);
    EXPECT_TRUE(parsed);
    if (!parsed)
    {
        return {};
    }

    crow::Response parseRes;
    std::optional<query_param::Query> query =
        query_param::parseParameters(parsed->params(), parseRes);
    EXPECT_TRUE(query);
    if (!query)
    {
        return {};
    }

    boost::urls::url satUrl(*parsed);
    filterSatelliteCollectionParams(satUrl);
    std::optional<query_param::Query> satQuery =
        query_param::parseParameters(satUrl.params(), parseRes);
    EXPECT_TRUE(satQuery);
    if (!satQuery)
    {
        return {};
    }

    crow::Response resp;
    populateFirmwareInventory(resp, "Sat", satCount);
    query_param::processTopAndSkip(*satQuery, resp);
    convertToSat(resp);

    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    populateFirmwareInventory(asyncResp->res, "Local", localCount);
    RedfishAggregator::processCollectionResponse("HGX", asyncResp, resp);

    query_param::processTopAndSkip(*query, asyncResp->res);
    return asyncResp->res.jsonValue;
}

std::vector<std::string> memberIds(const nlohmann::json& collection)
{
    std::vector<std::string> ids;
    nlohmann::json::const_iterator members = collection.find("Members");
    if (members == collection.end() || !members->is_array())
    {
        return ids;
    }
    for (const nlohmann::json& member : *members)
    {
        nlohmann::json::const_iterator id = member.find("@odata.id");
        ids.emplace_back((id != member.end() && id->is_string())
                             ? id->get<std::string>()
                             : std::string{});
    }
    return ids;
}

// $top and $skip must be applied once, to the merged collection, and
// Members@odata.count must count the whole merged collection.
TEST(processCollectionResponse, topAndSkipAppliedAfterMerge)
{
    constexpr size_t localCount = 33;
    constexpr size_t satCount = 19;
    constexpr size_t totalCount = localCount + satCount;
    constexpr size_t noTop = std::numeric_limits<size_t>::max();

    // The whole merged collection, in the order the client pages through
    const std::vector<std::string> all = memberIds(getMergedFirmwareInventory(
        "/redfish/v1/UpdateService/FirmwareInventory", localCount, satCount));
    ASSERT_EQ(all.size(), totalCount);

    struct TopSkipCase
    {
        std::string_view target;
        size_t skip;
        size_t top;
        size_t expectedMembers;
    };
    constexpr std::array<TopSkipCase, 6> cases{{
        {"/redfish/v1/UpdateService/FirmwareInventory?$top=10&$skip=50", 50, 10,
         2},
        {"/redfish/v1/UpdateService/FirmwareInventory?$skip=50", 50, noTop, 2},
        {"/redfish/v1/UpdateService/FirmwareInventory?$top=10", 0, 10, 10},
        {"/redfish/v1/UpdateService/FirmwareInventory?$top=4&$skip=2", 2, 4, 4},
        {"/redfish/v1/UpdateService/FirmwareInventory?$skip=1000", 1000, noTop,
         0},
        {"/redfish/v1/UpdateService/FirmwareInventory?$top=100", 0, 100,
         totalCount},
    }};

    for (const TopSkipCase& testCase : cases)
    {
        SCOPED_TRACE(testCase.target);
        const nlohmann::json collection =
            getMergedFirmwareInventory(testCase.target, localCount, satCount);

        nlohmann::json::const_iterator count =
            collection.find("Members@odata.count");
        ASSERT_NE(count, collection.end());
        EXPECT_EQ(*count, totalCount);

        // The page must be the right slice of the merged collection, not
        // only the right size.
        const size_t first = std::min(testCase.skip, all.size());
        const size_t last = std::min(
            first + std::min(testCase.top, all.size() - first), all.size());
        const std::vector<std::string> expected(
            all.begin() + static_cast<std::ptrdiff_t>(first),
            all.begin() + static_cast<std::ptrdiff_t>(last));
        EXPECT_EQ(expected.size(), testCase.expectedMembers);
        EXPECT_EQ(memberIds(collection), expected);
    }
}

void populateSensorCollection(crow::Response& resp, size_t count)
{
    nlohmann::json::array_t members;
    for (size_t i = 0; i < count; i++)
    {
        nlohmann::json::object_t member;
        member["@odata.id"] =
            std::format("/redfish/v1/Chassis/Chassis_0/Sensors/Sensor_{}", i);
        members.emplace_back(std::move(member));
    }

    resp.clear();
    resp.jsonValue["@odata.id"] = "/redfish/v1/Chassis/Chassis_0/Sensors";
    resp.jsonValue["@odata.type"] = "#SensorCollection.SensorCollection";
    resp.jsonValue["Members"] = std::move(members);
    resp.jsonValue["Members@odata.count"] = count;
    resp.addHeader("OData-Version", "4.0");
    resp.addHeader("Content-Type", "application/json");
    resp.result(boost::beast::http::status::ok);
}

// A GET forwarded whole to a satellite, such as
// /redfish/v1/Chassis/HGX_Chassis_0/Sensors?$skip=2&$top=5, keeps its query
// string. The satellite pages its collection once, and the aggregator hands
// that page back as it is: processResponse() does not page, and
// setUpRedfishRouteWithDelegation() does not run processAllParams() on a
// forwarded request.
TEST(processResponse, forwardedCollectionPagedOnce)
{
    constexpr size_t satCount = 20;

    struct ForwardedCase
    {
        std::string_view query;
        size_t expectedMembers;
        size_t firstMember;
    };
    constexpr std::array<ForwardedCase, 5> cases{{
        {"$skip=2", 18, 2},
        {"$top=5", 5, 0},
        {"$skip=2&$top=5", 5, 2},
        {"$skip=5&$top=5", 5, 5},
        {"$skip=30", 0, 0},
    }};

    // The aggregator leaves a forwarded request's query to the satellite
    EXPECT_FALSE(
        query_param::processQueryLocally(boost::beast::http::verb::get, true));

    for (const ForwardedCase& testCase : cases)
    {
        SCOPED_TRACE(testCase.query);
        std::string target = std::format(
            "/redfish/v1/Chassis/HGX_Chassis_0/Sensors?{}", testCase.query);
        boost::system::result<boost::urls::url_view> parsed =
            boost::urls::parse_relative_ref(target);
        ASSERT_TRUE(parsed);
        if (!parsed)
        {
            return;
        }

        crow::Response parseRes;
        std::optional<query_param::Query> query =
            query_param::parseParameters(parsed->params(), parseRes);
        ASSERT_TRUE(query);
        if (!query)
        {
            return;
        }

        // The satellite applies the whole query it is sent
        crow::Response resp;
        populateSensorCollection(resp, satCount);
        query_param::processTopAndSkip(*query, resp);
        convertToSat(resp);

        auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
        RedfishAggregator::processResponse("HGX", asyncResp, resp);

        EXPECT_EQ(asyncResp->res.jsonValue["Members@odata.count"], satCount);
        const nlohmann::json::array_t* arr =
            asyncResp->res.jsonValue["Members"]
                .get_ptr<const nlohmann::json::array_t*>();
        ASSERT_NE(arr, nullptr);
        if (arr == nullptr)
        {
            return;
        }
        EXPECT_EQ(arr->size(), testCase.expectedMembers);
        if (!arr->empty())
        {
            const std::string* firstId =
                (*arr)[0]["@odata.id"].get_ptr<const std::string*>();
            ASSERT_NE(firstId, nullptr);
            if (firstId == nullptr)
            {
                return;
            }
            EXPECT_TRUE(firstId->ends_with(
                std::format("Sensor_{}", testCase.firstMember)));
        }
    }
}

void assertProcessResponseContentType(std::string_view contentType)
{
    crow::Response resp;
    resp.write("responseBody");
    resp.addHeader("Content-Type", contentType);
    resp.addHeader("Location", "/redfish/v1/Chassis/TestChassis");
    resp.addHeader("Link", "metadataLink");
    resp.addHeader("Retry-After", "120");

    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    RedfishAggregator::processResponse("prefix", asyncResp, resp);
    EXPECT_EQ(asyncResp->res.getHeaderValue("Content-Type"), contentType);
    EXPECT_EQ(asyncResp->res.getHeaderValue("Location"),
              "/redfish/v1/Chassis/prefix_TestChassis");
    EXPECT_EQ(asyncResp->res.getHeaderValue("Link"), "");
    EXPECT_EQ(asyncResp->res.getHeaderValue("Retry-After"), "120");
    EXPECT_EQ(*asyncResp->res.body(), "responseBody");
}

TEST(processResponse, DifferentContentType)
{
    assertProcessResponseContentType("application/xml");
    assertProcessResponseContentType("application/yaml");
    assertProcessResponseContentType("text/event-stream");
    assertProcessResponseContentType(";charset=utf-8");
}

bool containsSubordinateCollection(const std::string_view uri)
{
    return searchCollectionsArray(uri, SearchType::ContainsSubordinate);
}

bool containsCollection(const std::string_view uri)
{
    return searchCollectionsArray(uri, SearchType::Collection);
}

bool isCollOrCon(const std::string_view uri)
{
    return searchCollectionsArray(uri, SearchType::CollOrCon);
}

TEST(searchCollectionsArray, containsSubordinateValidURIs)
{
    EXPECT_TRUE(containsSubordinateCollection("/redfish/v1"));
    EXPECT_TRUE(containsSubordinateCollection("/redfish/v1/"));
    EXPECT_TRUE(
        containsSubordinateCollection("/redfish/v1/AggregationService"));
    EXPECT_TRUE(
        containsSubordinateCollection("/redfish/v1/CompositionService/"));
    EXPECT_TRUE(containsSubordinateCollection("/redfish/v1/JobService"));
    EXPECT_TRUE(containsSubordinateCollection("/redfish/v1/JobService/Log"));
    EXPECT_TRUE(containsSubordinateCollection("/redfish/v1/KeyService"));
    EXPECT_TRUE(containsSubordinateCollection("/redfish/v1/LicenseService/"));
    EXPECT_TRUE(containsSubordinateCollection("/redfish/v1/PowerEquipment"));
    EXPECT_TRUE(containsSubordinateCollection("/redfish/v1/TaskService"));
    EXPECT_TRUE(containsSubordinateCollection("/redfish/v1/TelemetryService"));
    EXPECT_TRUE(containsSubordinateCollection(
        "/redfish/v1/TelemetryService/LogService/"));
    EXPECT_TRUE(containsSubordinateCollection("/redfish/v1/UpdateService"));

    EXPECT_TRUE(containsSubordinateCollection(
        "/redfish/v1/UpdateService?$expand=.($levels=1)"));
}

TEST(searchCollectionsArray, containsSubordinateInvalidURIs)
{
    EXPECT_FALSE(containsSubordinateCollection(""));
    EXPECT_FALSE(containsSubordinateCollection("http://"));
    EXPECT_FALSE(containsSubordinateCollection("/redfish"));
    EXPECT_FALSE(containsSubordinateCollection("/redfish/"));
    EXPECT_FALSE(containsSubordinateCollection("/redfish//"));
    EXPECT_FALSE(containsSubordinateCollection("/redfish/v1//"));
    EXPECT_FALSE(containsSubordinateCollection("/redfish/v11"));
    EXPECT_FALSE(containsSubordinateCollection("/redfish/v11/"));
    EXPECT_FALSE(containsSubordinateCollection("www.test.com/redfish/v1"));
    EXPECT_FALSE(containsSubordinateCollection("/fail"));
    EXPECT_FALSE(containsSubordinateCollection(
        "/redfish/v1/AggregationService/Aggregates"));
    EXPECT_FALSE(containsSubordinateCollection(
        "/redfish/v1/AggregationService/AggregationSources/"));
    EXPECT_FALSE(containsSubordinateCollection("/redfish/v1/Cables/"));
    EXPECT_FALSE(
        containsSubordinateCollection("/redfish/v1/Chassis/chassisId"));
    EXPECT_FALSE(containsSubordinateCollection("/redfish/v1/Fake"));
    EXPECT_FALSE(
        containsSubordinateCollection("/redfish/v1/TelemetryService//"));
    EXPECT_FALSE(containsSubordinateCollection(
        "/redfish/v1/TelemetryService/LogService/Entries"));
    EXPECT_FALSE(containsSubordinateCollection(
        "/redfish/v1/UpdateService/SoftwareInventory/"));
    EXPECT_FALSE(containsSubordinateCollection(
        "/redfish/v1/UpdateService/SoftwareInventory/Te"));
    EXPECT_FALSE(containsSubordinateCollection(
        "/redfish/v1/UpdateService/SoftwareInventory2"));
}

TEST(searchCollectionsArray, collectionURIs)
{
    EXPECT_TRUE(containsCollection("/redfish/v1/Chassis"));
    EXPECT_TRUE(containsCollection("/redfish/v1/Chassis/"));
    EXPECT_TRUE(containsCollection("/redfish/v1/Managers"));
    EXPECT_TRUE(containsCollection("/redfish/v1/Systems"));
    EXPECT_TRUE(
        containsCollection("/redfish/v1/TelemetryService/LogService/Entries"));
    EXPECT_TRUE(
        containsCollection("/redfish/v1/TelemetryService/LogService/Entries/"));
    EXPECT_TRUE(
        containsCollection("/redfish/v1/UpdateService/FirmwareInventory"));
    EXPECT_TRUE(
        containsCollection("/redfish/v1/UpdateService/FirmwareInventory/"));

    EXPECT_FALSE(containsCollection("http://"));
    EXPECT_FALSE(containsCollection("/redfish/v11/Chassis"));
    EXPECT_FALSE(containsCollection("/redfish/v11/Chassis/"));
    EXPECT_FALSE(containsCollection("/redfish/v1"));
    EXPECT_FALSE(containsCollection("/redfish/v1/"));
    EXPECT_FALSE(containsCollection("/redfish/v1//"));
    EXPECT_FALSE(containsCollection("/redfish/v1/Chassis//"));
    EXPECT_FALSE(containsCollection("/redfish/v1/Chassis/Test"));
    EXPECT_FALSE(containsCollection("/redfish/v1/TelemetryService"));
    EXPECT_FALSE(containsCollection("/redfish/v1/TelemetryService/"));
    EXPECT_FALSE(containsCollection("/redfish/v1/UpdateService"));
    EXPECT_FALSE(
        containsCollection("/redfish/v1/UpdateService/FirmwareInventory/Test"));
    EXPECT_FALSE(
        containsCollection("/redfish/v1/UpdateService/FirmwareInventory/Tes/"));
    EXPECT_FALSE(
        containsCollection("/redfish/v1/UpdateService/SoftwareInventory/Te"));
    EXPECT_FALSE(
        containsCollection("/redfish/v1/UpdateService/SoftwareInventory2"));
    EXPECT_FALSE(containsCollection("/redfish/v11"));
    EXPECT_FALSE(containsCollection("/redfish/v11/"));
}

TEST(searchCollectionsArray, collectionOrContainsURIs)
{
    // Resources that are a top level collection or are uptree of one
    EXPECT_TRUE(isCollOrCon("/redfish/v1/"));
    EXPECT_TRUE(isCollOrCon("/redfish/v1/AggregationService"));
    EXPECT_TRUE(isCollOrCon("/redfish/v1/CompositionService/"));
    EXPECT_TRUE(isCollOrCon("/redfish/v1/Chassis"));
    EXPECT_TRUE(isCollOrCon("/redfish/v1/Cables/"));
    EXPECT_TRUE(isCollOrCon("/redfish/v1/Fabrics"));
    EXPECT_TRUE(isCollOrCon("/redfish/v1/Managers"));
    EXPECT_TRUE(isCollOrCon("/redfish/v1/UpdateService/FirmwareInventory"));
    EXPECT_TRUE(isCollOrCon("/redfish/v1/UpdateService/FirmwareInventory/"));

    EXPECT_FALSE(isCollOrCon("http://"));
    EXPECT_FALSE(isCollOrCon("/redfish/v11"));
    EXPECT_FALSE(isCollOrCon("/redfish/v11/"));
    EXPECT_FALSE(isCollOrCon("/redfish/v1/Chassis/Test"));
    EXPECT_FALSE(isCollOrCon("/redfish/v1/Managers/Test/"));
    EXPECT_FALSE(isCollOrCon("/redfish/v1/TaskService/Tasks/0"));
    EXPECT_FALSE(isCollOrCon("/redfish/v1/UpdateService/FirmwareInventory/Te"));
    EXPECT_FALSE(isCollOrCon("/redfish/v1/UpdateService/SoftwareInventory/Te"));
    EXPECT_FALSE(isCollOrCon("/redfish/v1/UpdateService/SoftwareInventory2"));
}

TEST(processContainsSubordinateResponse, addLinks)
{
    crow::Response resp;
    resp.result(200);
    nlohmann::json jsonValue;
    resp.addHeader("Content-Type", "application/json");
    jsonValue["@odata.id"] = "/redfish/v1";
    jsonValue["Fabrics"]["@odata.id"] = "/redfish/v1/Fabrics";
    jsonValue["Test"]["@odata.id"] = "/redfish/v1/Test";
    jsonValue["TelemetryService"]["@odata.id"] = "/redfish/v1/TelemetryService";
    jsonValue["UpdateService"]["@odata.id"] = "/redfish/v1/UpdateService";
    resp.write(
        jsonValue.dump(2, ' ', true, nlohmann::json::error_handler_t::replace));

    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    asyncResp->res.result(200);
    asyncResp->res.jsonValue["@odata.id"] = "/redfish/v1";
    asyncResp->res.jsonValue["Chassis"]["@odata.id"] = "/redfish/v1/Chassis";

    RedfishAggregator::processContainsSubordinateResponse(
        "prefix", asyncResp, resp);
    EXPECT_EQ(asyncResp->res.jsonValue["Chassis"]["@odata.id"],
              "/redfish/v1/Chassis");
    EXPECT_EQ(asyncResp->res.jsonValue["Fabrics"]["@odata.id"],
              "/redfish/v1/Fabrics");
    EXPECT_EQ(asyncResp->res.jsonValue["TelemetryService"]["@odata.id"],
              "/redfish/v1/TelemetryService");
    EXPECT_EQ(asyncResp->res.jsonValue["UpdateService"]["@odata.id"],
              "/redfish/v1/UpdateService");
    EXPECT_FALSE(asyncResp->res.jsonValue.contains("Test"));
}

TEST(processContainsSubordinateResponse, localNotOK)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    asyncResp->res.addHeader("Content-Type", "application/json");
    messages::resourceNotFound(asyncResp->res, "", "");

    // This field was added by resourceNotFound()
    // Sanity test to make sure it gets removed later
    EXPECT_TRUE(asyncResp->res.jsonValue.contains("error"));

    crow::Response resp;
    resp.result(200);
    nlohmann::json jsonValue;
    resp.addHeader("Content-Type", "application/json");
    jsonValue["@odata.id"] = "/redfish/v1";
    jsonValue["@odata.type"] = "#ServiceRoot.v1_11_0.ServiceRoot";
    jsonValue["Id"] = "RootService";
    jsonValue["Name"] = "Root Service";
    jsonValue["Fabrics"]["@odata.id"] = "/redfish/v1/Fabrics";
    jsonValue["Test"]["@odata.id"] = "/redfish/v1/Test";
    jsonValue["TelemetryService"]["@odata.id"] = "/redfish/v1/TelemetryService";
    jsonValue["UpdateService"]["@odata.id"] = "/redfish/v1/UpdateService";
    resp.write(
        jsonValue.dump(2, ' ', true, nlohmann::json::error_handler_t::replace));

    RedfishAggregator::processContainsSubordinateResponse(
        "prefix", asyncResp, resp);

    // Most of the response should get copied over since asyncResp is a 404
    EXPECT_EQ(asyncResp->res.resultInt(), 200);
    EXPECT_EQ(asyncResp->res.jsonValue["@odata.id"], "/redfish/v1");
    EXPECT_EQ(asyncResp->res.jsonValue["@odata.type"],
              "#ServiceRoot.v1_11_0.ServiceRoot");
    EXPECT_EQ(asyncResp->res.jsonValue["Id"], "RootService");
    EXPECT_EQ(asyncResp->res.jsonValue["Name"], "Root Service");

    EXPECT_EQ(asyncResp->res.jsonValue["Fabrics"]["@odata.id"],
              "/redfish/v1/Fabrics");
    EXPECT_EQ(asyncResp->res.jsonValue["TelemetryService"]["@odata.id"],
              "/redfish/v1/TelemetryService");
    EXPECT_EQ(asyncResp->res.jsonValue["UpdateService"]["@odata.id"],
              "/redfish/v1/UpdateService");
    EXPECT_FALSE(asyncResp->res.jsonValue.contains("Test"));
    EXPECT_FALSE(asyncResp->res.jsonValue.contains("error"));

    // Test for local response being partially populated before throwing error
    asyncResp = std::make_shared<bmcweb::AsyncResp>();
    asyncResp->res.addHeader("Content-Type", "application/json");
    asyncResp->res.jsonValue["Chassis"]["@odata.id"] = "/redfish/v1/Chassis";
    asyncResp->res.jsonValue["Fake"]["@odata.id"] = "/redfish/v1/Fake";
    messages::internalError(asyncResp->res);

    RedfishAggregator::processContainsSubordinateResponse(
        "prefix", asyncResp, resp);

    // These should also be copied over since asyncResp is a 500
    EXPECT_EQ(asyncResp->res.resultInt(), 200);
    EXPECT_EQ(asyncResp->res.jsonValue["@odata.id"], "/redfish/v1");
    EXPECT_EQ(asyncResp->res.jsonValue["@odata.type"],
              "#ServiceRoot.v1_11_0.ServiceRoot");
    EXPECT_EQ(asyncResp->res.jsonValue["Id"], "RootService");
    EXPECT_EQ(asyncResp->res.jsonValue["Name"], "Root Service");

    EXPECT_EQ(asyncResp->res.jsonValue["Fabrics"]["@odata.id"],
              "/redfish/v1/Fabrics");
    EXPECT_EQ(asyncResp->res.jsonValue["TelemetryService"]["@odata.id"],
              "/redfish/v1/TelemetryService");
    EXPECT_EQ(asyncResp->res.jsonValue["UpdateService"]["@odata.id"],
              "/redfish/v1/UpdateService");
    EXPECT_FALSE(asyncResp->res.jsonValue.contains("Test"));
    EXPECT_FALSE(asyncResp->res.jsonValue.contains("error"));

    // These fields should still be present
    EXPECT_EQ(asyncResp->res.jsonValue["Chassis"]["@odata.id"],
              "/redfish/v1/Chassis");
    EXPECT_EQ(asyncResp->res.jsonValue["Fake"]["@odata.id"],
              "/redfish/v1/Fake");
}

TEST(processContainsSubordinateResponse, noValidLinks)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    asyncResp->res.result(500);
    asyncResp->res.jsonValue["Chassis"]["@odata.id"] = "/redfish/v1/Chassis";

    crow::Response resp;
    resp.result(200);
    nlohmann::json jsonValue;
    resp.addHeader("Content-Type", "application/json");
    jsonValue["@odata.id"] = "/redfish/v1";
    resp.write(
        jsonValue.dump(2, ' ', true, nlohmann::json::error_handler_t::replace));

    RedfishAggregator::processContainsSubordinateResponse(
        "prefix", asyncResp, resp);

    // We won't add any links from response so asyncResp shouldn't change
    EXPECT_EQ(asyncResp->res.resultInt(), 500);
    EXPECT_EQ(asyncResp->res.jsonValue["Chassis"]["@odata.id"],
              "/redfish/v1/Chassis");
    EXPECT_FALSE(asyncResp->res.jsonValue.contains("@odata.id"));

    // Sat response is non-500 so it shouldn't get copied over
    asyncResp->res.result(200);
    resp.result(500);
    jsonValue["Fabrics"]["@odata.id"] = "/redfish/v1/Fabrics";
    jsonValue["Test"]["@odata.id"] = "/redfish/v1/Test";
    jsonValue["TelemetryService"]["@odata.id"] = "/redfish/v1/TelemetryService";
    jsonValue["UpdateService"]["@odata.id"] = "/redfish/v1/UpdateService";
    resp.write(
        jsonValue.dump(2, ' ', true, nlohmann::json::error_handler_t::replace));

    RedfishAggregator::processContainsSubordinateResponse(
        "prefix", asyncResp, resp);

    EXPECT_EQ(asyncResp->res.resultInt(), 200);
    EXPECT_EQ(asyncResp->res.jsonValue["Chassis"]["@odata.id"],
              "/redfish/v1/Chassis");
    EXPECT_FALSE(asyncResp->res.jsonValue.contains("@odata.id"));
    EXPECT_FALSE(asyncResp->res.jsonValue.contains("Fabrics"));
    EXPECT_FALSE(asyncResp->res.jsonValue.contains("Test"));
    EXPECT_FALSE(asyncResp->res.jsonValue.contains("TelemetryService"));
    EXPECT_FALSE(asyncResp->res.jsonValue.contains("UpdateService"));
}

// createNewRequest() builds the request that the aggregator forwards to a
// satellite BMC.  For a singular (prefixed) satellite resource the aggregator
// forwards every method -- see "Aggregating a Resource" in docs/AGGREGATION.md
// -- so the forwarded copy must preserve the original method, target, and body
// while dropping the client's credentials.  These cases lock in that contract,
// which previously had no coverage.
TEST(createNewRequest, PreservesNonGetMethodTargetAndBody)
{
    std::error_code ec;
    crow::Request req(R"({"ResetType":"ForceRestart"})", ec);
    ASSERT_FALSE(ec);
    req.method(boost::beast::http::verb::post);
    ASSERT_TRUE(
        req.target("/redfish/v1/Systems/system/Actions/ComputerSystem.Reset"));

    crow::Request forwarded = createNewRequest(req);

    EXPECT_EQ(forwarded.method(), boost::beast::http::verb::post);
    EXPECT_EQ(forwarded.target(),
              "/redfish/v1/Systems/system/Actions/ComputerSystem.Reset");
    EXPECT_EQ(forwarded.body(), R"({"ResetType":"ForceRestart"})");
}

TEST(createNewRequest, PreservesPatchBody)
{
    std::error_code ec;
    crow::Request req(R"({"AssetTag":"rack-7"})", ec);
    ASSERT_FALSE(ec);
    req.method(boost::beast::http::verb::patch);
    ASSERT_TRUE(req.target("/redfish/v1/Chassis/chassis"));

    crow::Request forwarded = createNewRequest(req);

    EXPECT_EQ(forwarded.method(), boost::beast::http::verb::patch);
    EXPECT_EQ(forwarded.body(), R"({"AssetTag":"rack-7"})");
}

TEST(createNewRequest, FiltersAuthTokenKeepsHostAndContentType)
{
    std::error_code ec;
    crow::Request req("body", ec);
    ASSERT_FALSE(ec);
    req.method(boost::beast::http::verb::post);
    ASSERT_TRUE(req.target("/redfish/v1/Systems/system"));
    req.addHeader(boost::beast::http::field::host, "127.0.0.1");
    req.addHeader(boost::beast::http::field::content_type, "application/json");
    req.addHeader("X-Auth-Token", "topsecret");

    crow::Request forwarded = createNewRequest(req);

    bool hasHost = false;
    bool hasContentType = false;
    std::string acceptValue;
    bool hasAuthToken = false;
    for (const auto& field : forwarded.fields())
    {
        if (field.name() == boost::beast::http::field::host)
        {
            hasHost = true;
        }
        else if (field.name() == boost::beast::http::field::content_type)
        {
            hasContentType = true;
        }
        else if (field.name() == boost::beast::http::field::accept)
        {
            acceptValue = field.value();
        }
        else if (field.name_string() == "X-Auth-Token")
        {
            hasAuthToken = true;
        }
    }
    EXPECT_TRUE(hasHost);
    EXPECT_TRUE(hasContentType);
    EXPECT_EQ(acceptValue, "application/json, application/octet-stream");
    // The client's auth token must not be leaked to the satellite BMC
    EXPECT_FALSE(hasAuthToken);
}

} // namespace
} // namespace redfish
