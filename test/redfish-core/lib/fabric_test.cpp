// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright OpenBMC Authors
#include "async_resp.hpp"
#include "dbus_singleton.hpp"
#include "dbus_utility.hpp"
#include "fabric.hpp"
#include "http_response.hpp"
#include "utils/nvidia_fabric_utils.hpp"

#include <boost/asio/io_context.hpp>
#include <boost/beast/http/status.hpp>
#include <nlohmann/json.hpp>
#include <sdbusplus/asio/connection.hpp>
#include <sdbusplus/asio/object_server.hpp>
#include <sdbusplus/bus.hpp>
#include <sdbusplus/exception.hpp>

#include <array>
#include <chrono>
#include <memory>
#include <ostream>
#include <string>
#include <utility>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

namespace redfish
{
namespace nvidia_fabric_utils
{

// Print fields explicitly so Google Mock does not read struct padding.
// Google Test requires the name PrintTo for ADL lookup.
// NOLINTNEXTLINE(readability-identifier-naming)
inline void PrintTo(const SwitchResetBackend& backend, std::ostream* os)
{
    *os << "{service: " << backend.service << ", isAsync: " << backend.isAsync
        << "}";
}

} // namespace nvidia_fabric_utils

namespace
{

using ::testing::FieldsAre;
using ::testing::Optional;

constexpr const char* switchPath =
    "/xyz/openbmc_project/inventory/system/fabric0/switch0";
constexpr const char* switchUri =
    "/redfish/v1/Fabrics/fabric0/Switches/switch0";

TEST(GetSwitchResetBackend, ResetAsyncWithControlResetSelectsAsync)
{
    const auto backend = nvidia_fabric_utils::getSwitchResetBackend(
        {{"async",
          {"xyz.openbmc_project.Control.ResetAsync",
           "xyz.openbmc_project.Control.Reset"}}});

    EXPECT_THAT(backend, Optional(FieldsAre("async", true)));
}

TEST(GetSwitchResetBackend, ProcessorResetOnlySelectsSync)
{
    const auto backend = nvidia_fabric_utils::getSwitchResetBackend(
        {{"sync", {"xyz.openbmc_project.Control.Processor.Reset"}}});

    EXPECT_THAT(backend, Optional(FieldsAre("sync", false)));
}

TEST(PopulateSwitchResetAction, SupportedBackendAddsAction)
{
    const std::array<dbus::utility::MapperGetObject, 2> serviceMaps{{
        {{"async",
          {"xyz.openbmc_project.Control.ResetAsync",
           "xyz.openbmc_project.Control.Reset"}}},
        {{"sync", {"xyz.openbmc_project.Control.Processor.Reset"}}},
    }};

    for (const auto& serviceMap : serviceMaps)
    {
        SCOPED_TRACE(serviceMap.front().first);
        auto response = std::make_shared<bmcweb::AsyncResp>();
        nvidia_fabric_utils::populateSwitchResetAction(response, switchUri,
                                                       serviceMap);

        const nlohmann::json& payload = response->res.jsonValue;
        ASSERT_TRUE(payload.contains("Actions"));
        ASSERT_TRUE(payload["Actions"].contains("#Switch.Reset"));
        const nlohmann::json& action = payload["Actions"]["#Switch.Reset"];
        EXPECT_EQ(
            action.at("target"),
            "/redfish/v1/Fabrics/fabric0/Switches/switch0/Actions/Switch.Reset");
        EXPECT_EQ(action.at("ResetType@Redfish.AllowableValues"),
                  nlohmann::json::array({"ForceRestart"}));
    }
}

TEST(PopulateSwitchResetAction, AsyncWithoutControlResetOmitsAction)
{
    auto response = std::make_shared<bmcweb::AsyncResp>();
    nvidia_fabric_utils::populateSwitchResetAction(
        response, switchUri,
        {{"async", {"xyz.openbmc_project.Control.ResetAsync"}}});

    EXPECT_FALSE(response->res.jsonValue.contains("Actions"));
}

TEST(SwitchPostReset, AsyncWithoutControlResetIsNotSupported)
{
    const std::array<dbus::utility::MapperGetObject, 3> serviceMaps{{
        {{"async", {"xyz.openbmc_project.Control.ResetAsync"}}},
        {{"both",
          {"xyz.openbmc_project.Control.ResetAsync",
           "xyz.openbmc_project.Control.Processor.Reset"}}},
        {{"async", {"xyz.openbmc_project.Control.ResetAsync"}},
         {"sync",
          {"xyz.openbmc_project.Control.Reset",
           "xyz.openbmc_project.Control.Processor.Reset"}}},
    }};

    for (const auto& serviceMap : serviceMaps)
    {
        std::shared_ptr<bmcweb::AsyncResp> response =
            std::make_shared<bmcweb::AsyncResp>();

        nvidia_fabric_utils::postReset(response, "switch0", switchPath,
                                       "ForceRestart", serviceMap);

        EXPECT_EQ(response->res.result(),
                  boost::beast::http::status::bad_request);
        EXPECT_EQ(response->res.jsonValue["error"]["code"],
                  "Base.1.21.ActionNotSupported");
    }
}

TEST(SwitchPostReset, ForceRestartDispatchesResetAndReturnsSuccess)
{
    constexpr const char* resetInterface =
        "xyz.openbmc_project.Control.Processor.Reset";
    boost::asio::io_context ioc;
    std::shared_ptr<sdbusplus::asio::connection> backend;
    std::unique_ptr<sdbusplus::asio::connection> client;
    try
    {
        backend = std::make_shared<sdbusplus::asio::connection>(
            ioc, sdbusplus::bus::new_user());
        client = std::make_unique<sdbusplus::asio::connection>(
            ioc, sdbusplus::bus::new_user());
    }
    catch (const sdbusplus::exception::SdBusError& e)
    {
        GTEST_SKIP() << "Session D-Bus unavailable: " << e.what();
    }

    ::testing::MockFunction<int()> reset;
    EXPECT_CALL(reset, Call()).WillOnce(::testing::Return(0));
    sdbusplus::asio::object_server server(backend, true);
    auto intf = server.add_interface(switchPath, resetInterface);
    ASSERT_TRUE(intf->register_property(
        "ResetType",
        std::string("xyz.openbmc_project.Control.Processor.Reset.ResetTypes."
                    "ForceRestart")));
    ASSERT_TRUE(intf->register_method("Reset", reset.AsStdFunction()));
    ASSERT_TRUE(intf->initialize());

    auto response = std::make_shared<bmcweb::AsyncResp>();
    auto* previousBus =
        std::exchange(crow::connections::systemBus, client.get());
    nvidia_fabric_utils::postReset(
        response, "switch0", switchPath, "ForceRestart",
        {{backend->get_unique_name(), {resetInterface}}});
    ioc.run_for(std::chrono::seconds(1));
    crow::connections::systemBus = previousBus;

    EXPECT_EQ(response->res.result(), boost::beast::http::status::ok);
    EXPECT_EQ(response->res.jsonValue["@Message.ExtendedInfo"][0]["MessageId"],
              "Base.1.21.Success");
}

} // namespace
} // namespace redfish
