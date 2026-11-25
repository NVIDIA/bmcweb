// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES.
// All rights reserved.

#include "async_resp.hpp"
#include "commit_image.hpp"
#include "dbus_utility.hpp"
#include "nvidia_update_service.hpp"

#include <asm-generic/errno.h>
#include <unistd.h>

#include <boost/beast/http/status.hpp>
#include <boost/system/errc.hpp>
#include <boost/system/error_code.hpp>
#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>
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

} // namespace
} // namespace redfish
