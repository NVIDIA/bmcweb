// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES.
// All rights reserved.

#include "bmcweb_config.h"

#include "async_resp.hpp"
#include "commit_image.hpp"
#include "dbus_singleton.hpp"
#include "dbus_utility.hpp"
#include "error_messages.hpp"
#include "nvidia_update_service.hpp"
#include "update_messages.hpp"
#include "utils/redfish_response_utils.hpp"

#include <asm-generic/errno.h>
#include <unistd.h>

#include <boost/asio/io_context.hpp>
#include <boost/beast/http/status.hpp>
#include <boost/system/errc.hpp>
#include <boost/system/error_code.hpp>
#include <nlohmann/json.hpp>
#include <sdbusplus/asio/connection.hpp>
#include <sdbusplus/message/native_types.hpp>

#include <cerrno>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <functional>
#include <ios>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <gtest/gtest.h>

namespace redfish
{
namespace
{

class CommitImageAllowListTest : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        path = (std::filesystem::temp_directory_path() /
                ("bmcweb_allowlist_" + std::to_string(getpid())))
                   .string();
        write("");
    }

    void TearDown() override
    {
        std::error_code ec;
        std::filesystem::remove(path, ec);
    }

    void write(std::string_view contents) const
    {
        std::ofstream out(path, std::ios::trunc);
        out << contents;
    }

    std::string path;
};

TEST_F(CommitImageAllowListTest, MissingFileIsNotConfigured)
{
    std::filesystem::remove(path);
    CommitImageAllowList list = loadCommitImageAllowList(path);
    EXPECT_EQ(list.state, CommitImageAllowListState::notConfigured);
    EXPECT_TRUE(list.values.empty());
}

TEST_F(CommitImageAllowListTest, EmptyFileIsNotConfigured)
{
    write(" \n");
    CommitImageAllowList list = loadCommitImageAllowList(path);
    EXPECT_EQ(list.state, CommitImageAllowListState::notConfigured);
}

TEST_F(CommitImageAllowListTest, NoEntriesIsNotConfigured)
{
    write(R"({"FwUuidMap":{}})");
    EXPECT_EQ(loadCommitImageAllowList(path).state,
              CommitImageAllowListState::notConfigured);
    write(R"({"Other":1})");
    EXPECT_EQ(loadCommitImageAllowList(path).state,
              CommitImageAllowListState::notConfigured);
}

TEST_F(CommitImageAllowListTest, MalformedJsonFailsClosed)
{
    write(R"({"FwUuidMap":)");
    CommitImageAllowList list = loadCommitImageAllowList(path);
    EXPECT_EQ(list.state, CommitImageAllowListState::loadFailed);
    EXPECT_TRUE(list.values.empty());
}

TEST_F(CommitImageAllowListTest, WrongShapeFailsClosed)
{
    write(R"([1,2])");
    EXPECT_EQ(loadCommitImageAllowList(path).state,
              CommitImageAllowListState::loadFailed);
    write(R"({"FwUuidMap":["a"]})");
    EXPECT_EQ(loadCommitImageAllowList(path).state,
              CommitImageAllowListState::loadFailed);
    write(R"({"FwUuidMap":{"/a":1}})");
    EXPECT_EQ(loadCommitImageAllowList(path).state,
              CommitImageAllowListState::loadFailed);
}

TEST_F(CommitImageAllowListTest, UnreadableFileFailsClosed)
{
    std::filesystem::remove(path);
    std::filesystem::create_directory(path);
    EXPECT_EQ(loadCommitImageAllowList(path).state,
              CommitImageAllowListState::loadFailed);
    std::filesystem::remove(path);
}

TEST_F(CommitImageAllowListTest, EntriesAreLoaded)
{
    write(R"({"FwUuidMap":{"/xyz/a":"uuid-a","/xyz/b":2,"/xyz/c":"uuid-c"}})");
    CommitImageAllowList list = loadCommitImageAllowList(path);
    EXPECT_EQ(list.state, CommitImageAllowListState::loaded);
    ASSERT_EQ(list.values.size(), 2U);
    EXPECT_EQ(list.values[0].inventoryUri, "/xyz/a");
    EXPECT_EQ(list.values[0].uuid, "uuid-a");
    EXPECT_EQ(list.values[1].inventoryUri, "/xyz/c");
}

TEST(CommitImageInfoFromImageCopy, ListsEachFirmwareOnce)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    std::map<std::string, ChassisInfo> chassisMap;
    chassisMap["A"].softwarePaths = {"/xyz/openbmc_project/software/fw_b",
                                     "/xyz/openbmc_project/software/fw_a"};
    chassisMap["B"].softwarePaths = {"/xyz/openbmc_project/software/fw_a", "/"};

    nvidia::updateParametersForCommitImageInfoFromImageCopy(
        asyncResp, chassisMap);

    const nlohmann::json& params = asyncResp->res.jsonValue["Parameters"];
    ASSERT_EQ(params.size(), 1U);
    EXPECT_EQ(params[0]["Name"], "Targets");
    EXPECT_EQ(params[0]["AllowableValues"],
              nlohmann::json::array(
                  {"/redfish/v1/UpdateService/FirmwareInventory/fw_a",
                   "/redfish/v1/UpdateService/FirmwareInventory/fw_b"}));
}

class CommitImageRejectionTest : public ::testing::Test
{
  protected:
    static constexpr const char* updateInProgress =
        "com.nvidia.ImageCopy.ErrorCode.UpdateInProgress";
    static constexpr const char* imageCopyInProgress =
        "com.nvidia.ImageCopy.ErrorCode.ImageCopyInProgress";

    static void reject(
        const std::shared_ptr<CommitImageAggregationContext>& ctx,
        const std::string& chassis, const std::string& errorCode)
    {
        reportImageCopyErrorCode(ctx, chassis,
                                 {"/xyz/openbmc_project/software/" + chassis},
                                 errorCode);
    }

    std::shared_ptr<bmcweb::AsyncResp> asyncResp =
        std::make_shared<bmcweb::AsyncResp>();
};

TEST_F(CommitImageRejectionTest, RejectionIsReportedInErrorObject)
{
    {
        auto ctx =
            std::make_shared<CommitImageAggregationContext>(asyncResp, 1);
        reject(ctx, "HGX_FW_BMC_0", updateInProgress);
    }

    EXPECT_EQ(asyncResp->res.result(),
              boost::beast::http::status::internal_server_error);
    const nlohmann::json& json = asyncResp->res.jsonValue;
    EXPECT_FALSE(json.contains("@Message.ExtendedInfo"));
    nlohmann::json expected = messages::updateInProgress();
    expected["MessageSeverity"] = "Critical";
    expected["MessageArgs"] = nlohmann::json::array(
        {"/redfish/v1/UpdateService/FirmwareInventory/HGX_FW_BMC_0"});
    expected["Resolution"] = "Wait for the current firmware update to "
                             "complete before initiating a new image copy "
                             "operation.";
    EXPECT_EQ(json["error"]["code"], expected["MessageId"]);
    EXPECT_EQ(json["error"]["message"], expected["Message"]);
    EXPECT_EQ(json["error"]["@Message.ExtendedInfo"],
              nlohmann::json::array({expected}));
}

TEST_F(CommitImageRejectionTest, EveryRejectionIsListedInErrorObject)
{
    {
        auto ctx =
            std::make_shared<CommitImageAggregationContext>(asyncResp, 2);
        reject(ctx, "HGX_FW_BMC_0", updateInProgress);
        reject(ctx, "HGX_FW_CPLD_0", imageCopyInProgress);
    }

    EXPECT_EQ(asyncResp->res.result(),
              boost::beast::http::status::internal_server_error);
    const nlohmann::json& json = asyncResp->res.jsonValue;
    EXPECT_FALSE(json.contains("@Message.ExtendedInfo"));
    const nlohmann::json& info = json["error"]["@Message.ExtendedInfo"];
    ASSERT_EQ(info.size(), 2U);
    EXPECT_EQ(info[0]["MessageId"], messages::updateInProgress()["MessageId"]);
    EXPECT_EQ(info[1]["MessageSeverity"], "Critical");
    EXPECT_FALSE(info[1].contains("Severity"));
    EXPECT_EQ(info[0]["MessageArgs"],
              nlohmann::json::array(
                  {"/redfish/v1/UpdateService/FirmwareInventory/"
                   "HGX_FW_BMC_0"}));
    EXPECT_EQ(info[1]["MessageArgs"],
              nlohmann::json::array(
                  {"/redfish/v1/UpdateService/FirmwareInventory/"
                   "HGX_FW_CPLD_0"}));
}

TEST_F(CommitImageRejectionTest, FailureWithoutErrorCodeNamesTheFirmware)
{
    {
        auto ctx =
            std::make_shared<CommitImageAggregationContext>(asyncResp, 1);
        ctx->reportResult({"/xyz/openbmc_project/software/HGX_FW_BMC_0"}, false,
                          "Base.1.16.0.GeneralError", "Critical",
                          "No image copy provider was found.");
    }

    EXPECT_EQ(asyncResp->res.result(),
              boost::beast::http::status::internal_server_error);
    const nlohmann::json& info =
        asyncResp->res.jsonValue["error"]["@Message.ExtendedInfo"];
    ASSERT_EQ(info.size(), 1U);
    EXPECT_EQ(info[0]["MessageSeverity"], "Critical");
    EXPECT_EQ(info[0]["MessageArgs"],
              nlohmann::json::array(
                  {"/redfish/v1/UpdateService/FirmwareInventory/"
                   "HGX_FW_BMC_0"}));
}

TEST_F(CommitImageRejectionTest, RejectionWithSuccessStaysOk)
{
    {
        auto ctx =
            std::make_shared<CommitImageAggregationContext>(asyncResp, 2);
        ctx->reportResult({"/xyz/openbmc_project/software/HGX_FW_CPLD_0"},
                          true);
        reject(ctx, "HGX_FW_BMC_0", updateInProgress);
    }

    EXPECT_EQ(asyncResp->res.result(), boost::beast::http::status::ok);
    const nlohmann::json& json = asyncResp->res.jsonValue;
    EXPECT_FALSE(json.contains("error"));
    const nlohmann::json& info = json["@Message.ExtendedInfo"];
    ASSERT_EQ(info.size(), 1U);
    EXPECT_EQ(info[0]["MessageId"], messages::updateInProgress()["MessageId"]);
    EXPECT_EQ(info[0]["MessageSeverity"], "Critical");
    EXPECT_FALSE(info[0].contains("Severity"));
}

TEST_F(CommitImageRejectionTest, AlreadyCompletedCopyStaysOk)
{
    {
        auto ctx =
            std::make_shared<CommitImageAggregationContext>(asyncResp, 1);
        reject(ctx, "HGX_FW_BMC_0",
               "com.nvidia.ImageCopy.ErrorCode.ImageCopyCompleted");
    }

    EXPECT_EQ(asyncResp->res.result(), boost::beast::http::status::ok);
    const nlohmann::json& json = asyncResp->res.jsonValue;
    EXPECT_FALSE(json.contains("error"));
    ASSERT_EQ(json["@Message.ExtendedInfo"].size(), 1U);
}

TEST_F(CommitImageRejectionTest, SuccessWithoutMessageReportsSuccess)
{
    {
        auto ctx =
            std::make_shared<CommitImageAggregationContext>(asyncResp, 1);
        ctx->reportResult({"/xyz/openbmc_project/software/HGX_FW_BMC_0"}, true);
    }

    EXPECT_EQ(asyncResp->res.result(), boost::beast::http::status::ok);
    const nlohmann::json& json = asyncResp->res.jsonValue;
    EXPECT_FALSE(json.contains("error"));
    ASSERT_EQ(json["@Message.ExtendedInfo"].size(), 1U);
    EXPECT_EQ(json["@Message.ExtendedInfo"][0]["MessageId"],
              messages::success()["MessageId"]);
}

TEST(CommitImageAdvertise, LoadedAllowListAdvertisesWithoutDiscovery)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    int lookups = 0;

    nvidia::advertiseCommitImage(
        asyncResp, CommitImageAllowListState::loaded,
        [&lookups](const std::shared_ptr<bmcweb::AsyncResp>&) { ++lookups; });

    EXPECT_EQ(lookups, 0);
    EXPECT_TRUE(asyncResp->res.jsonValue["Actions"]["Oem"].contains(
        "#NvidiaUpdateService.CommitImage"));
}

TEST(CommitImageAdvertise, NoAllowListDiscoversImageCopy)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    int lookups = 0;

    nvidia::advertiseCommitImage(
        asyncResp, CommitImageAllowListState::notConfigured,
        [&lookups](const std::shared_ptr<bmcweb::AsyncResp>& response) {
            ++lookups;
            nvidia::handleImageCopyPaths(
                response, boost::system::error_code{},
                {"/xyz/openbmc_project/inventory/system/chassis/a"});
        });

    EXPECT_EQ(lookups, 1);
    EXPECT_TRUE(asyncResp->res.jsonValue["Actions"]["Oem"].contains(
        "#NvidiaUpdateService.CommitImage"));
}

TEST(CommitImageAdvertise, BrokenAllowListHidesAction)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    int lookups = 0;

    nvidia::advertiseCommitImage(
        asyncResp, CommitImageAllowListState::loadFailed,
        [&lookups](const std::shared_ptr<bmcweb::AsyncResp>&) { ++lookups; });

    EXPECT_EQ(lookups, 0);
    EXPECT_FALSE(asyncResp->res.jsonValue.contains("Actions"));
}

TEST(CommitImageAdvertise, ImageCopyObjectAdvertisesAction)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();

    nvidia::handleImageCopyPaths(
        asyncResp, boost::system::error_code{},
        {"/xyz/openbmc_project/inventory/system/chassis/a"});

    const nlohmann::json& action =
        asyncResp->res
            .jsonValue["Actions"]["Oem"]["#NvidiaUpdateService.CommitImage"];
    EXPECT_EQ(action["target"], "/redfish/v1/UpdateService/Actions/Oem/"
                                "NvidiaUpdateService.CommitImage");
    EXPECT_EQ(action["@Redfish.ActionInfo"],
              "/redfish/v1/UpdateService/Oem/Nvidia/CommitImageActionInfo");
}

TEST(CommitImageAdvertise, NoImageCopyObjectHidesAction)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();

    nvidia::handleImageCopyPaths(asyncResp, boost::system::error_code{}, {});

    EXPECT_FALSE(asyncResp->res.jsonValue.contains("Actions"));
}

TEST(CommitImageAdvertise, MapperErrorHidesAction)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();

    nvidia::handleImageCopyPaths(
        asyncResp,
        boost::system::errc::make_error_code(boost::system::errc::io_error),
        {"/xyz/openbmc_project/inventory/system/chassis/a"});

    EXPECT_FALSE(asyncResp->res.jsonValue.contains("Actions"));
}

class ActiveSlotCheckTest : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        asyncResp = std::make_shared<bmcweb::AsyncResp>();
        state = std::make_shared<CollectionState>();
        state->asyncResp = asyncResp;
        state->callback = [this](const std::map<std::string, ChassisInfo>& m) {
            ++callbackCount;
            collected = m;
        };
        // one lookup is outstanding, as in the real discovery
        state->pendingOps = 1;
    }

    void check(const boost::system::error_code& ec,
               const dbus::utility::MapperEndPoints& slots)
    {
        handleActiveSlotCheck(state, "HGX_IRoT_GPU_0",
                              "/xyz/openbmc_project/software/HGX_FW_GPU_0",
                              "/xyz/openbmc_project/inventory/system/chassis/"
                              "HGX_IRoT_GPU_0",
                              ec, slots);
    }

    void checkType(const boost::system::error_code& ec,
                   const std::string& slotType)
    {
        handleSlotTypeCheck(state, "HGX_IRoT_GPU_0",
                            "/xyz/openbmc_project/software/HGX_FW_GPU_0",
                            "/xyz/openbmc_project/inventory/system/chassis/"
                            "HGX_IRoT_GPU_0",
                            ec, slotType);
    }

    std::shared_ptr<bmcweb::AsyncResp> asyncResp;
    std::shared_ptr<CollectionState> state;
    std::map<std::string, ChassisInfo> collected;
    int callbackCount = 0;
};

TEST(ERoTOwnFirmwareSlotType, OnlyFullEcTypeIsTheERoTItself)
{
    EXPECT_TRUE(isERoTOwnFirmwareSlotType(
        "xyz.openbmc_project.Software.Slot.FirmwareType.EC"));
    EXPECT_FALSE(isERoTOwnFirmwareSlotType(
        "xyz.openbmc_project.Software.Slot.FirmwareType.AP"));
    EXPECT_FALSE(isERoTOwnFirmwareSlotType(""));
    // Only the full type string matches
    EXPECT_FALSE(isERoTOwnFirmwareSlotType("EC"));
    EXPECT_FALSE(isERoTOwnFirmwareSlotType(".EC"));
    EXPECT_FALSE(isERoTOwnFirmwareSlotType(
        "xyz.openbmc_project.Software.Slot.FirmwareType.NotEC"));
}

TEST_F(ActiveSlotCheckTest, ProtectedFirmwareIsKept)
{
    checkType({}, "xyz.openbmc_project.Software.Slot.FirmwareType.AP");

    EXPECT_EQ(callbackCount, 1);
    ASSERT_EQ(collected.size(), 1U);
    auto it = collected.find("HGX_IRoT_GPU_0");
    ASSERT_NE(it, collected.end());
    ASSERT_EQ(it->second.softwarePaths.size(), 1U);
    EXPECT_EQ(it->second.softwarePaths[0],
              "/xyz/openbmc_project/software/HGX_FW_GPU_0");
    EXPECT_EQ(asyncResp->res.result(), boost::beast::http::status::ok);
}

TEST_F(ActiveSlotCheckTest, FirmwareOfTheRoTItselfIsSkipped)
{
    checkType({}, "xyz.openbmc_project.Software.Slot.FirmwareType.EC");

    EXPECT_EQ(callbackCount, 1);
    EXPECT_TRUE(collected.empty());
    EXPECT_EQ(asyncResp->res.result(), boost::beast::http::status::ok);
}

TEST_F(ActiveSlotCheckTest, UnreadableSlotTypeKeepsTheSoftware)
{
    checkType(
        boost::system::errc::make_error_code(boost::system::errc::io_error),
        "");

    EXPECT_EQ(callbackCount, 1);
    ASSERT_EQ(collected.size(), 1U);
    auto it = collected.find("HGX_IRoT_GPU_0");
    ASSERT_NE(it, collected.end());
    EXPECT_EQ(it->second.softwarePaths.size(), 1U);
    EXPECT_EQ(asyncResp->res.result(), boost::beast::http::status::ok);
}

TEST_F(ActiveSlotCheckTest, SoftwareWithoutActiveSlotIsSkipped)
{
    check({}, {});

    EXPECT_EQ(callbackCount, 1);
    EXPECT_TRUE(collected.empty());
    EXPECT_EQ(asyncResp->res.result(), boost::beast::http::status::ok);
}

TEST_F(ActiveSlotCheckTest, MissingAssociationIsSkipped)
{
    // sd-bus maps a missing D-Bus object to EBADR
    check(boost::system::error_code(EBADR, boost::system::generic_category()),
          {});

    EXPECT_EQ(callbackCount, 1);
    EXPECT_TRUE(collected.empty());
    EXPECT_EQ(asyncResp->res.result(), boost::beast::http::status::ok);
}

TEST_F(ActiveSlotCheckTest, DbusErrorFailsRequestWithoutPartialResult)
{
    check(boost::system::errc::make_error_code(boost::system::errc::io_error),
          {});

    EXPECT_EQ(asyncResp->res.result(),
              boost::beast::http::status::internal_server_error);
    // the callback would start image copies for a partial set of software
    EXPECT_EQ(callbackCount, 0);
}

TEST_F(ActiveSlotCheckTest, FailureIsKeptWhenOtherLookupsFinishLater)
{
    state->pendingOps = 2;

    check(boost::system::errc::make_error_code(boost::system::errc::io_error),
          {});
    EXPECT_EQ(callbackCount, 0);

    // the second lookup completes after the failure
    checkType({}, "xyz.openbmc_project.Software.Slot.FirmwareType.AP");
    EXPECT_EQ(callbackCount, 0);
    EXPECT_EQ(asyncResp->res.result(),
              boost::beast::http::status::internal_server_error);
}

TEST(AppendProcessorRelatedItem, NamesTheProcessorOnce)
{
    const std::string processorUri =
        "/redfish/v1/Systems/" + std::string(BMCWEB_REDFISH_SYSTEM_URI_NAME) +
        "/Processors/CPU_0";
    nlohmann::json relatedItem = nlohmann::json::array();

    appendProcessorRelatedItem(relatedItem, "CPU_0");
    appendProcessorRelatedItem(relatedItem, "CPU_0");

    ASSERT_EQ(relatedItem.size(), size_t{1});
    EXPECT_EQ(relatedItem[0]["@odata.id"], processorUri);
}

TEST(AppendProcessorRelatedItem, KeepsOtherItemsAndProcessors)
{
    const std::string chassisUri = "/redfish/v1/Chassis/CPU_0";
    nlohmann::json relatedItem =
        nlohmann::json::array({{{"@odata.id", chassisUri}}});

    appendProcessorRelatedItem(relatedItem, "CPU_0");
    appendProcessorRelatedItem(relatedItem, "CPU_1");

    ASSERT_EQ(relatedItem.size(), size_t{3});
    EXPECT_EQ(relatedItem[0]["@odata.id"], chassisUri);
}

} // namespace

namespace nvidia
{
namespace
{

constexpr const char* chassisPath =
    "/xyz/openbmc_project/inventory/system/chassis/Chassis_0";
constexpr const char* adapterPath =
    "/xyz/openbmc_project/inventory/system/chassis/NIC_0";
constexpr const char* portPath =
    "/xyz/openbmc_project/inventory/system/chassis/NIC_0/Ports/Port_0";
constexpr const char* portUri =
    "/redfish/v1/Chassis/Chassis_0/NetworkAdapters/NIC_0/Ports/Port_0";
constexpr const char* adapterUri =
    "/redfish/v1/Chassis/Chassis_0/NetworkAdapters/NIC_0";
constexpr const char* inventoryService = "xyz.openbmc_project.Inventory";

PortRelatedItemContext contextFor(const std::string& swPartNumber)
{
    PortRelatedItemContext ctx;
    ctx.swId = "Transceiver_0_Firmware";
    ctx.swPath = "/xyz/openbmc_project/software/Transceiver_0_Firmware";
    ctx.portPath = portPath;
    ctx.portUri = portUri;
    ctx.swPartNumber = swPartNumber;
    ctx.transceiverPath = std::string(portPath) + "/Transceiver";
    return ctx;
}

boost::system::error_code errorCode(int value)
{
    return {value, boost::system::generic_category()};
}

void expectNothingRendered(const std::shared_ptr<bmcweb::AsyncResp>& asyncResp)
{
    EXPECT_EQ(asyncResp->res.result(), boost::beast::http::status::ok);
    EXPECT_FALSE(asyncResp->res.jsonValue.contains("RelatedItem"));
    EXPECT_FALSE(asyncResp->res.jsonValue.contains("RelatedItem@odata.count"));
    EXPECT_FALSE(asyncResp->res.jsonValue.contains("Manufacturer"));
}

void expectInternalError(const std::shared_ptr<bmcweb::AsyncResp>& asyncResp)
{
    EXPECT_EQ(asyncResp->res.result(),
              boost::beast::http::status::internal_server_error);
    EXPECT_EQ(asyncResp->res.jsonValue["error"]["code"],
              "Base.1.21.InternalError");
    EXPECT_FALSE(asyncResp->res.jsonValue.contains("RelatedItem"));
}

void expectOnlyTheAdapter(const std::shared_ptr<bmcweb::AsyncResp>& asyncResp)
{
    nlohmann::json& json = asyncResp->res.jsonValue;
    ASSERT_EQ(json["RelatedItem"].size(), size_t{1});
    EXPECT_EQ(json["RelatedItem"][0]["@odata.id"], adapterUri);
    EXPECT_EQ(json["RelatedItem@odata.count"], size_t{1});
    EXPECT_FALSE(json.contains("Manufacturer"));
}

void addAdapter(const std::shared_ptr<bmcweb::AsyncResp>& asyncResp)
{
    const std::function<void(const std::string&)> noContinuation;
    afterGetNetworkAdapterParentChassis(
        asyncResp, sdbusplus::object_path(adapterPath), noContinuation, {},
        {chassisPath});
}

TEST(PortUriFromAdapterUri, AppendsThePortToTheAdapterUri)
{
    EXPECT_EQ(portUriFromAdapterUri(adapterUri, portPath), portUri);
}

TEST(ObjectImplements, LooksAtEveryService)
{
    const dbus::utility::MapperGetObject object = {
        {"service.one", {std::string(inventoryChassisInterface)}},
        {"service.two", {std::string(inventoryNetworkInterface)}}};

    EXPECT_TRUE(objectImplements(object, inventoryNetworkInterface));
    EXPECT_TRUE(objectImplements(object, inventoryChassisInterface));
    EXPECT_FALSE(objectImplements(object, inventoryBoardInterface));
    EXPECT_FALSE(objectImplements({}, inventoryNetworkInterface));
}

TEST(ApplyPortRelatedItem, MatchAddsPortAndManufacturer)
{
    std::shared_ptr<bmcweb::AsyncResp> asyncResp =
        std::make_shared<bmcweb::AsyncResp>();

    applyPortRelatedItem(asyncResp, contextFor("PN-1"), "PN-1", "VENDOR");

    nlohmann::json& json = asyncResp->res.jsonValue;
    ASSERT_TRUE(json.contains("RelatedItem"));
    ASSERT_EQ(json["RelatedItem"].size(), size_t{1});
    EXPECT_EQ(json["RelatedItem"][0]["@odata.id"], portUri);
    EXPECT_EQ(json["RelatedItem@odata.count"], size_t{1});
    EXPECT_EQ(json["Manufacturer"], "VENDOR");
}

TEST(ApplyPortRelatedItem, KeepsOtherItemsAndDeduplicates)
{
    std::shared_ptr<bmcweb::AsyncResp> asyncResp =
        std::make_shared<bmcweb::AsyncResp>();
    asyncResp->res.jsonValue["RelatedItem"] =
        nlohmann::json::array({{{"@odata.id", adapterUri}}});
    asyncResp->res.jsonValue["RelatedItem@odata.count"] = size_t{1};

    applyPortRelatedItem(asyncResp, contextFor("PN-1"), "PN-1", "VENDOR");
    applyPortRelatedItem(asyncResp, contextFor("PN-1"), "PN-1", "VENDOR");

    nlohmann::json& json = asyncResp->res.jsonValue;
    ASSERT_EQ(json["RelatedItem"].size(), size_t{2});
    EXPECT_EQ(json["RelatedItem"][0]["@odata.id"], adapterUri);
    EXPECT_EQ(json["RelatedItem"][1]["@odata.id"], portUri);
    EXPECT_EQ(json["RelatedItem@odata.count"], size_t{2});
}

TEST(ApplyPortRelatedItem, MismatchWithholdsBoth)
{
    std::shared_ptr<bmcweb::AsyncResp> asyncResp =
        std::make_shared<bmcweb::AsyncResp>();

    applyPortRelatedItem(asyncResp, contextFor("PN-1"), "PN-2", "VENDOR");

    expectNothingRendered(asyncResp);
}

TEST(ApplyPortRelatedItem, EmptyPartNumbersNeverMatch)
{
    std::shared_ptr<bmcweb::AsyncResp> asyncResp =
        std::make_shared<bmcweb::AsyncResp>();

    applyPortRelatedItem(asyncResp, contextFor(""), "", "VENDOR");

    expectNothingRendered(asyncResp);
}

TEST(ApplyPortRelatedItem, NotSupportedPartNumbersNeverMatch)
{
    std::shared_ptr<bmcweb::AsyncResp> asyncResp =
        std::make_shared<bmcweb::AsyncResp>();
    asyncResp->res.jsonValue["RelatedItem"] =
        nlohmann::json::array({{{"@odata.id", adapterUri}}});
    asyncResp->res.jsonValue["RelatedItem@odata.count"] = size_t{1};
    const std::string marker(propertyNotSupported);

    applyPortRelatedItem(asyncResp, contextFor(marker), marker, "VENDOR");

    expectOnlyTheAdapter(asyncResp);

    // The marker on one side only is an ordinary mismatch.
    applyPortRelatedItem(asyncResp, contextFor("PN-1"), marker, "VENDOR");
    applyPortRelatedItem(asyncResp, contextFor(marker), "PN-1", "VENDOR");

    expectOnlyTheAdapter(asyncResp);
}

TEST(ApplyPortRelatedItem, TransceiverManufacturerWins)
{
    std::shared_ptr<bmcweb::AsyncResp> asyncResp =
        std::make_shared<bmcweb::AsyncResp>();
    asyncResp->res.jsonValue["Manufacturer"] = "FIRMWARE VENDOR";

    applyPortRelatedItem(asyncResp, contextFor("PN-1"), "PN-1", "VENDOR");

    EXPECT_EQ(asyncResp->res.jsonValue["Manufacturer"], "VENDOR");
}

TEST(ApplyPortRelatedItem, EmptyManufacturerIsNotRendered)
{
    std::shared_ptr<bmcweb::AsyncResp> asyncResp =
        std::make_shared<bmcweb::AsyncResp>();

    applyPortRelatedItem(asyncResp, contextFor("PN-1"), "PN-1", "");

    EXPECT_TRUE(asyncResp->res.jsonValue.contains("RelatedItem"));
    EXPECT_FALSE(asyncResp->res.jsonValue.contains("Manufacturer"));
}

TEST(ApplyPortRelatedItem, InvalidManufacturerKeepsThePublishedValue)
{
    std::shared_ptr<bmcweb::AsyncResp> asyncResp =
        std::make_shared<bmcweb::AsyncResp>();
    asyncResp->res.jsonValue["Manufacturer"] = "FIRMWARE VENDOR";

    applyPortRelatedItem(asyncResp, contextFor("PN-1"), "PN-1",
                         "VEN\x01"
                         "DOR");

    EXPECT_TRUE(asyncResp->res.jsonValue.contains("RelatedItem"));
    EXPECT_EQ(asyncResp->res.jsonValue["Manufacturer"], "FIRMWARE VENDOR");
}

TEST(ApplyPortRelatedItem, NotSupportedManufacturerKeepsThePublishedValue)
{
    std::shared_ptr<bmcweb::AsyncResp> asyncResp =
        std::make_shared<bmcweb::AsyncResp>();
    asyncResp->res.jsonValue["Manufacturer"] = "FIRMWARE VENDOR";

    applyPortRelatedItem(asyncResp, contextFor("PN-1"), "PN-1",
                         std::string(propertyNotSupported));

    EXPECT_TRUE(asyncResp->res.jsonValue.contains("RelatedItem"));
    EXPECT_EQ(asyncResp->res.jsonValue["Manufacturer"], "FIRMWARE VENDOR");
}

TEST(NetworkAdapterRelatedItem, ListedOnceForBothPorts)
{
    std::shared_ptr<bmcweb::AsyncResp> asyncResp =
        std::make_shared<bmcweb::AsyncResp>();
    const sdbusplus::object_path adapter(adapterPath);
    std::vector<std::string> links;
    const std::function<void(const std::string&)> keepLink =
        [&links](const std::string& link) { links.push_back(link); };

    afterGetNetworkAdapterParentChassis(asyncResp, adapter, keepLink, {},
                                        {chassisPath});
    afterGetNetworkAdapterParentChassis(asyncResp, adapter, keepLink, {},
                                        {chassisPath});

    expectOnlyTheAdapter(asyncResp);
    // Each port gets the adapter URI that its Port URI is built from.
    ASSERT_EQ(links.size(), size_t{2});
    EXPECT_EQ(links[0], adapterUri);
    EXPECT_EQ(links[1], adapterUri);
    EXPECT_EQ(portUriFromAdapterUri(links[0], portPath), portUri);
}

TEST(NetworkAdapterRelatedItem, ParentChassisErrorAddsNothing)
{
    std::shared_ptr<bmcweb::AsyncResp> asyncResp =
        std::make_shared<bmcweb::AsyncResp>();
    bool called = false;
    const std::function<void(const std::string&)> markCalled =
        [&called](const std::string& /*link*/) { called = true; };

    afterGetNetworkAdapterParentChassis(
        asyncResp, sdbusplus::object_path(adapterPath), markCalled,
        errorCode(EBADR), {});

    expectNothingRendered(asyncResp);
    EXPECT_FALSE(called);
}

TEST(NetworkAdapterRelatedItem, UnresolvedChassisIsListedButNotHandedOn)
{
    std::shared_ptr<bmcweb::AsyncResp> asyncResp =
        std::make_shared<bmcweb::AsyncResp>();
    std::vector<std::string> links;
    const std::function<void(const std::string&)> keepLink =
        [&links](const std::string& link) { links.push_back(link); };

    // The association exists but names no chassis.
    afterGetNetworkAdapterParentChassis(
        asyncResp, sdbusplus::object_path(adapterPath), keepLink, {}, {});

    nlohmann::json& json = asyncResp->res.jsonValue;
    ASSERT_EQ(json["RelatedItem"].size(), size_t{1});
    EXPECT_EQ(json["RelatedItem"][0]["@odata.id"],
              "/redfish/v1/Chassis/Networkadapter/NetworkAdapters/NIC_0");
    EXPECT_EQ(json["RelatedItem@odata.count"], size_t{1});
    EXPECT_TRUE(links.empty());

    // A resolved chassis hands its URI on, once per call.
    afterGetNetworkAdapterParentChassis(
        asyncResp, sdbusplus::object_path(adapterPath), keepLink, {},
        {chassisPath});

    ASSERT_EQ(links.size(), size_t{1});
    EXPECT_EQ(links[0], adapterUri);
}

TEST(NetworkAdapterRelatedItem, AdapterThatIsItsOwnChassis)
{
    std::shared_ptr<bmcweb::AsyncResp> asyncResp =
        std::make_shared<bmcweb::AsyncResp>();
    const sdbusplus::object_path adapter(chassisPath);
    const std::string ownChassisUri =
        "/redfish/v1/Chassis/Chassis_0/NetworkAdapters/Chassis_0";
    std::string link;
    const std::function<void(const std::string&)> keepLink =
        [&link](const std::string& uri) { link = uri; };

    getRelatedItemsNetworkAdapter(asyncResp, adapter, true, keepLink);
    getRelatedItemsNetworkAdapter(asyncResp, adapter, true);

    nlohmann::json& json = asyncResp->res.jsonValue;
    ASSERT_EQ(json["RelatedItem"].size(), size_t{1});
    EXPECT_EQ(json["RelatedItem"][0]["@odata.id"], ownChassisUri);
    EXPECT_EQ(json["RelatedItem@odata.count"], size_t{1});
    EXPECT_EQ(link, ownChassisUri);
    EXPECT_EQ(portUriFromAdapterUri(link, portPath),
              ownChassisUri + "/Ports/Port_0");
}

TEST(NetworkAdapterRelatedItem, StaysWhenThePartNumberDiffers)
{
    std::shared_ptr<bmcweb::AsyncResp> asyncResp =
        std::make_shared<bmcweb::AsyncResp>();

    addAdapter(asyncResp);
    applyPortRelatedItem(asyncResp, contextFor("PN-1"), "PN-2", "VENDOR");

    expectOnlyTheAdapter(asyncResp);
}

TEST(NetworkAdapterRelatedItem, StaysWithoutTransceiverAsset)
{
    std::shared_ptr<bmcweb::AsyncResp> asyncResp =
        std::make_shared<bmcweb::AsyncResp>();
    std::shared_ptr<PortRelatedItemContext> ctx =
        std::make_shared<PortRelatedItemContext>(contextFor("PN-1"));

    addAdapter(asyncResp);
    afterGetTransceiverObjectForPort(asyncResp, ctx, {}, {});

    expectOnlyTheAdapter(asyncResp);
}

TEST(NetworkAdapterRelatedItem, ListedWithThePortOnAMatch)
{
    std::shared_ptr<bmcweb::AsyncResp> asyncResp =
        std::make_shared<bmcweb::AsyncResp>();

    addAdapter(asyncResp);
    applyPortRelatedItem(asyncResp, contextFor("PN-1"), "PN-1", "VENDOR");

    nlohmann::json& json = asyncResp->res.jsonValue;
    ASSERT_EQ(json["RelatedItem"].size(), size_t{2});
    EXPECT_EQ(json["RelatedItem"][0]["@odata.id"], adapterUri);
    EXPECT_EQ(json["RelatedItem"][1]["@odata.id"], portUri);
    EXPECT_EQ(json["RelatedItem@odata.count"], size_t{2});
    EXPECT_EQ(json["Manufacturer"], "VENDOR");
}

TEST(AfterGetTransceiverAssetForPort, ErrorWithholds)
{
    std::shared_ptr<bmcweb::AsyncResp> asyncResp =
        std::make_shared<bmcweb::AsyncResp>();
    std::shared_ptr<PortRelatedItemContext> ctx =
        std::make_shared<PortRelatedItemContext>(contextFor("PN-1"));

    afterGetTransceiverAssetForPort(asyncResp, ctx, errorCode(EBADR), {});

    expectNothingRendered(asyncResp);
}

TEST(AfterGetTransceiverAssetForPort, WrongTypeIsInternalError)
{
    std::shared_ptr<bmcweb::AsyncResp> asyncResp =
        std::make_shared<bmcweb::AsyncResp>();
    std::shared_ptr<PortRelatedItemContext> ctx =
        std::make_shared<PortRelatedItemContext>(contextFor("PN-1"));
    dbus::utility::DBusPropertiesMap properties = {
        {"PartNumber", true}, {"Manufacturer", std::string("VENDOR")}};

    afterGetTransceiverAssetForPort(asyncResp, ctx, {}, properties);

    expectInternalError(asyncResp);
}

TEST(AfterGetTransceiverAssetForPort, MissingPartNumberIsAMismatch)
{
    std::shared_ptr<bmcweb::AsyncResp> asyncResp =
        std::make_shared<bmcweb::AsyncResp>();
    std::shared_ptr<PortRelatedItemContext> ctx =
        std::make_shared<PortRelatedItemContext>(contextFor("PN-1"));
    dbus::utility::DBusPropertiesMap properties = {
        {"Manufacturer", std::string("VENDOR")}};

    afterGetTransceiverAssetForPort(asyncResp, ctx, {}, properties);

    expectNothingRendered(asyncResp);
}

TEST(AfterGetTransceiverAssetForPort, MatchingPartNumberAddsBoth)
{
    std::shared_ptr<bmcweb::AsyncResp> asyncResp =
        std::make_shared<bmcweb::AsyncResp>();
    std::shared_ptr<PortRelatedItemContext> ctx =
        std::make_shared<PortRelatedItemContext>(contextFor("PN-1"));
    dbus::utility::DBusPropertiesMap properties = {
        {"PartNumber", std::string("PN-1")},
        {"Manufacturer", std::string("VENDOR")},
        {"SerialNumber", std::string("SN-1")}};

    afterGetTransceiverAssetForPort(asyncResp, ctx, {}, properties);

    nlohmann::json& json = asyncResp->res.jsonValue;
    EXPECT_EQ(json["RelatedItem@odata.count"], size_t{1});
    EXPECT_EQ(json["RelatedItem"][0]["@odata.id"], portUri);
    EXPECT_EQ(json["Manufacturer"], "VENDOR");
}

TEST(AfterGetTransceiverAssetForPort, NotAvailableWithholdsPortAndManufacturer)
{
    std::shared_ptr<bmcweb::AsyncResp> asyncResp =
        std::make_shared<bmcweb::AsyncResp>();
    asyncResp->res.jsonValue["Manufacturer"] = "FIRMWARE VENDOR";
    std::shared_ptr<PortRelatedItemContext> ctx =
        std::make_shared<PortRelatedItemContext>(contextFor("PN-1"));
    dbus::utility::DBusPropertiesMap properties = {
        {"PartNumber", std::string("PN-1")},
        {"Manufacturer", std::string("VENDOR")},
        {"Available", false}};

    afterGetTransceiverAssetForPort(asyncResp, ctx, {}, properties);

    nlohmann::json& json = asyncResp->res.jsonValue;
    EXPECT_EQ(asyncResp->res.result(), boost::beast::http::status::ok);
    EXPECT_FALSE(json.contains("RelatedItem"));
    EXPECT_EQ(json["Manufacturer"], "FIRMWARE VENDOR");
}

TEST(AfterGetTransceiverAssetForPort, AvailableAddsPortAndManufacturer)
{
    std::shared_ptr<bmcweb::AsyncResp> asyncResp =
        std::make_shared<bmcweb::AsyncResp>();
    asyncResp->res.jsonValue["Manufacturer"] = "FIRMWARE VENDOR";
    std::shared_ptr<PortRelatedItemContext> ctx =
        std::make_shared<PortRelatedItemContext>(contextFor("PN-1"));
    dbus::utility::DBusPropertiesMap properties = {
        {"PartNumber", std::string("PN-1")},
        {"Manufacturer", std::string("VENDOR")},
        {"Available", true}};

    afterGetTransceiverAssetForPort(asyncResp, ctx, {}, properties);

    nlohmann::json& json = asyncResp->res.jsonValue;
    EXPECT_EQ(json["RelatedItem@odata.count"], size_t{1});
    EXPECT_EQ(json["RelatedItem"][0]["@odata.id"], portUri);
    EXPECT_EQ(json["Manufacturer"], "VENDOR");
}

TEST(AfterGetTransceiverAssetForPort, AvailableWrongTypeIsInternalError)
{
    std::shared_ptr<bmcweb::AsyncResp> asyncResp =
        std::make_shared<bmcweb::AsyncResp>();
    std::shared_ptr<PortRelatedItemContext> ctx =
        std::make_shared<PortRelatedItemContext>(contextFor("PN-1"));
    dbus::utility::DBusPropertiesMap properties = {
        {"PartNumber", std::string("PN-1")},
        {"Manufacturer", std::string("VENDOR")},
        {"Available", std::string("true")}};

    afterGetTransceiverAssetForPort(asyncResp, ctx, {}, properties);

    expectInternalError(asyncResp);
}

TEST(AfterGetTransceiverObjectForPort, MissingAssetInterfaceWithholds)
{
    std::shared_ptr<PortRelatedItemContext> ctx =
        std::make_shared<PortRelatedItemContext>(contextFor("PN-1"));
    {
        std::shared_ptr<bmcweb::AsyncResp> asyncResp =
            std::make_shared<bmcweb::AsyncResp>();
        afterGetTransceiverObjectForPort(asyncResp, ctx, errorCode(EBADR), {});
        expectNothingRendered(asyncResp);
    }
    {
        std::shared_ptr<bmcweb::AsyncResp> asyncResp =
            std::make_shared<bmcweb::AsyncResp>();
        afterGetTransceiverObjectForPort(asyncResp, ctx, {}, {});
        expectNothingRendered(asyncResp);
    }
    {
        std::shared_ptr<bmcweb::AsyncResp> asyncResp =
            std::make_shared<bmcweb::AsyncResp>();
        afterGetTransceiverObjectForPort(asyncResp, ctx, errorCode(ETIMEDOUT),
                                         {});
        expectNothingRendered(asyncResp);
    }
}

TEST(AfterGetPortTransceiverForRelatedItem, MissingTransceiverWithholds)
{
    std::shared_ptr<bmcweb::AsyncResp> asyncResp =
        std::make_shared<bmcweb::AsyncResp>();
    std::shared_ptr<PortRelatedItemContext> ctx =
        std::make_shared<PortRelatedItemContext>(contextFor("PN-1"));

    afterGetPortTransceiverForRelatedItem(asyncResp, ctx, errorCode(EBADR), {});
    afterGetPortTransceiverForRelatedItem(asyncResp, ctx, {}, {});

    expectNothingRendered(asyncResp);
}

TEST(AfterGetSoftwarePartNumber, ErrorWithholds)
{
    std::shared_ptr<bmcweb::AsyncResp> asyncResp =
        std::make_shared<bmcweb::AsyncResp>();
    std::shared_ptr<PortRelatedItemContext> ctx =
        std::make_shared<PortRelatedItemContext>(contextFor(""));

    afterGetSoftwarePartNumber(asyncResp, ctx, errorCode(EBADR), {});

    expectNothingRendered(asyncResp);
    EXPECT_TRUE(ctx->swPartNumber.empty());
}

TEST(AfterGetSoftwarePartNumber, WrongTypeIsInternalError)
{
    std::shared_ptr<bmcweb::AsyncResp> asyncResp =
        std::make_shared<bmcweb::AsyncResp>();
    std::shared_ptr<PortRelatedItemContext> ctx =
        std::make_shared<PortRelatedItemContext>(contextFor(""));
    dbus::utility::DBusPropertiesMap properties = {{"PartNumber", true}};

    afterGetSoftwarePartNumber(asyncResp, ctx, {}, properties);

    expectInternalError(asyncResp);
}

TEST(AfterGetSoftwarePartNumber, NoPartNumberStopsTheLookup)
{
    std::shared_ptr<bmcweb::AsyncResp> asyncResp =
        std::make_shared<bmcweb::AsyncResp>();
    std::shared_ptr<PortRelatedItemContext> ctx =
        std::make_shared<PortRelatedItemContext>(contextFor(""));
    dbus::utility::DBusPropertiesMap noPartNumber = {
        {"Manufacturer", std::string("VENDOR")}};
    dbus::utility::DBusPropertiesMap emptyPartNumber = {
        {"PartNumber", std::string()}};

    afterGetSoftwarePartNumber(asyncResp, ctx, {}, noPartNumber);
    afterGetSoftwarePartNumber(asyncResp, ctx, {}, emptyPartNumber);

    expectNothingRendered(asyncResp);
    EXPECT_TRUE(ctx->swPartNumber.empty());
}

TEST(AfterGetSoftwareAssetObject, MissingAssetWithholds)
{
    std::shared_ptr<bmcweb::AsyncResp> asyncResp =
        std::make_shared<bmcweb::AsyncResp>();
    std::shared_ptr<PortRelatedItemContext> ctx =
        std::make_shared<PortRelatedItemContext>(contextFor(""));

    afterGetSoftwareAssetObject(asyncResp, ctx, errorCode(EBADR), {});
    afterGetSoftwareAssetObject(asyncResp, ctx, errorCode(EIO), {});
    afterGetSoftwareAssetObject(asyncResp, ctx, {}, {});

    expectNothingRendered(asyncResp);
}

TEST(AfterGetPortParentObject, OtherDeviceAddsNothing)
{
    std::shared_ptr<bmcweb::AsyncResp> asyncResp =
        std::make_shared<bmcweb::AsyncResp>();
    std::shared_ptr<PortRelatedItemContext> ctx =
        std::make_shared<PortRelatedItemContext>(contextFor("PN-1"));
    ctx->portUri.clear();
    const dbus::utility::MapperGetObject board = {
        {inventoryService, {std::string(inventoryBoardInterface)}}};

    afterGetPortParentObject(asyncResp, ctx, adapterPath, errorCode(EBADR), {});
    afterGetPortParentObject(asyncResp, ctx, adapterPath, errorCode(EIO), {});
    afterGetPortParentObject(asyncResp, ctx, adapterPath, {}, {});
    afterGetPortParentObject(asyncResp, ctx, adapterPath, {}, board);

    expectNothingRendered(asyncResp);
    EXPECT_TRUE(ctx->portUri.empty());
}

TEST(AfterGetPortParentDevice, MissingAdapterWithholds)
{
    std::shared_ptr<bmcweb::AsyncResp> asyncResp =
        std::make_shared<bmcweb::AsyncResp>();
    std::shared_ptr<PortRelatedItemContext> ctx =
        std::make_shared<PortRelatedItemContext>(contextFor(""));

    afterGetPortParentDevice(asyncResp, ctx, errorCode(EBADR), {});
    afterGetPortParentDevice(asyncResp, ctx, {}, {});

    expectNothingRendered(asyncResp);
}

// Disabled: afterPortAdapterLink() issues the mapper call for the firmware
// object, and a unit test has no system bus to send it on.
TEST(AfterPortAdapterLink, DISABLED_DerivesThePortUriOnSystemBus)
{
    boost::asio::io_context ioc;
    sdbusplus::asio::connection conn(ioc);
    crow::connections::systemBus = &conn;
    std::shared_ptr<bmcweb::AsyncResp> asyncResp =
        std::make_shared<bmcweb::AsyncResp>();
    std::shared_ptr<PortRelatedItemContext> ctx =
        std::make_shared<PortRelatedItemContext>(contextFor("PN-1"));
    ctx->portUri.clear();

    afterPortAdapterLink(asyncResp, ctx, adapterUri);
    ioc.run_for(std::chrono::milliseconds(100));
    crow::connections::systemBus = nullptr;

    // The firmware object does not exist: the Port is not listed.
    EXPECT_EQ(ctx->portUri, portUri);
    expectNothingRendered(asyncResp);
}

// Disabled: getRelatedItemsPort() only issues the first mapper call, and a
// unit test has no system bus to send it on.
TEST(GetRelatedItemsPort, DISABLED_UnknownPortAddsNothingOnSystemBus)
{
    boost::asio::io_context ioc;
    sdbusplus::asio::connection conn(ioc);
    crow::connections::systemBus = &conn;
    std::shared_ptr<bmcweb::AsyncResp> asyncResp =
        std::make_shared<bmcweb::AsyncResp>();

    getRelatedItemsPort(
        asyncResp,
        sdbusplus::object_path(
            "/xyz/openbmc_project/software/Transceiver_0_Firmware"),
        sdbusplus::object_path(portPath));
    ioc.run_for(std::chrono::milliseconds(100));
    crow::connections::systemBus = nullptr;

    // The port has no parent_device association: nothing is listed.
    expectNothingRendered(asyncResp);
}

} // namespace
} // namespace nvidia
} // namespace redfish
