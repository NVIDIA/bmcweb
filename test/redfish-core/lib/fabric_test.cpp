// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright OpenBMC Authors
#include "async_resp.hpp"
#include "dbus_singleton.hpp"
#include "dbus_utility.hpp"
#include "fabric.hpp"
#include "generated/enums/resource.hpp"
#include "http_response.hpp"
#include "utils/nvidia_fabric_utils.hpp"

#include <boost/asio/error.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/beast/http/status.hpp>
#include <boost/system/errc.hpp>
#include <boost/system/error_code.hpp>
#include <boost/system/linux_error.hpp>
#include <nlohmann/json.hpp>
#include <sdbusplus/asio/connection.hpp>
#include <sdbusplus/asio/object_server.hpp>
#include <sdbusplus/bus.hpp>
#include <sdbusplus/exception.hpp>
#include <sdbusplus/message/native_types.hpp>

#include <array>
#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

namespace redfish
{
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

TEST(SwitchPostReset, ForceRestartDispatchesAsyncResetAndReturnsSuccess)
{
    constexpr const char* resetTypeInterface =
        "xyz.openbmc_project.Control.Reset";
    constexpr const char* resetInterface =
        "xyz.openbmc_project.Control.ResetAsync";
    static constexpr const char* operationPath =
        "/xyz/openbmc_project/async/status/1";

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

    ::testing::MockFunction<sdbusplus::object_path()> reset;
    EXPECT_CALL(reset, Call()).WillOnce([] {
        return sdbusplus::object_path(operationPath);
    });

    sdbusplus::asio::object_server server(backend, true);
    auto resetType = server.add_interface(switchPath, resetTypeInterface);
    ASSERT_TRUE(resetType->register_property(
        "ResetType",
        std::string(
            "xyz.openbmc_project.Control.Reset.ResetTypes.ForceRestart")));
    ASSERT_TRUE(resetType->initialize());

    auto resetAction = server.add_interface(switchPath, resetInterface);
    ASSERT_TRUE(resetAction->register_method("Reset", reset.AsStdFunction()));
    ASSERT_TRUE(resetAction->initialize());

    auto status =
        server.add_interface(operationPath, "com.nvidia.Async.Status");
    ASSERT_TRUE(status->register_property(
        "Status",
        std::string("com.nvidia.Async.Status.AsyncOperationStatus.Success")));
    ASSERT_TRUE(status->initialize());

    auto value = server.add_interface(operationPath, "com.nvidia.Async.Value");
    ASSERT_TRUE(value->register_property("Value", 0));
    ASSERT_TRUE(value->initialize());

    auto response = std::make_shared<bmcweb::AsyncResp>();
    auto* previousBus =
        std::exchange(crow::connections::systemBus, client.get());
    nvidia_fabric_utils::postReset(
        response, "switch0", switchPath, "ForceRestart",
        {{backend->get_unique_name(), {resetInterface, resetTypeInterface}}});
    ioc.run_for(std::chrono::seconds(1));
    crow::connections::systemBus = previousBus;

    EXPECT_EQ(response->res.result(), boost::beast::http::status::ok);
    EXPECT_EQ(response->res.jsonValue["@Message.ExtendedInfo"][0]["MessageId"],
              "Base.1.21.Success");
}

TEST(DbusToRfPowerState, MapsKnownValues)
{
    EXPECT_EQ(dbusToRfPowerState(
                  "xyz.openbmc_project.State.Decorator.PowerState.State.On"),
              resource::PowerState::On);
    EXPECT_EQ(dbusToRfPowerState(
                  "xyz.openbmc_project.State.Decorator.PowerState.State.Off"),
              resource::PowerState::Off);
    EXPECT_EQ(
        dbusToRfPowerState(
            "xyz.openbmc_project.State.Decorator.PowerState.State.PoweringOn"),
        resource::PowerState::PoweringOn);
    EXPECT_EQ(dbusToRfPowerState(
                  "xyz.openbmc_project.State.Decorator.PowerState."
                  "State.PoweringOff"),
              resource::PowerState::PoweringOff);
}

TEST(DbusToRfPowerState, UnmappedValueReturnsNullopt)
{
    EXPECT_EQ(
        dbusToRfPowerState(
            "xyz.openbmc_project.State.Decorator.PowerState.State.Unknown"),
        std::nullopt);
    EXPECT_EQ(dbusToRfPowerState("On"), std::nullopt);
    EXPECT_EQ(dbusToRfPowerState(""), std::nullopt);
}

TEST(AfterGetSwitchPowerState, GenericErrorReportsInternalError)
{
    auto response = std::make_shared<bmcweb::AsyncResp>();
    boost::system::error_code ec = boost::asio::error::invalid_argument;

    afterGetSwitchPowerState(response, switchPath, ec, "");

    EXPECT_EQ(response->res.result(),
              boost::beast::http::status::internal_server_error);
}

TEST(AfterGetSwitchPowerState, AbsentPropertyOmitsPowerState)
{
    auto response = std::make_shared<bmcweb::AsyncResp>();
    boost::system::error_code ec =
        boost::system::linux_error::bad_request_descriptor;

    afterGetSwitchPowerState(response, switchPath, ec, "");

    EXPECT_EQ(response->res.result(), boost::beast::http::status::ok);
    EXPECT_FALSE(response->res.jsonValue.contains("PowerState"));
}

TEST(AfterGetSwitchPowerState, UnmappedValueOmitsPowerState)
{
    auto response = std::make_shared<bmcweb::AsyncResp>();
    boost::system::error_code ec;

    afterGetSwitchPowerState(
        response, switchPath, ec,
        "xyz.openbmc_project.State.Decorator.PowerState.State.Unknown");

    EXPECT_EQ(response->res.result(), boost::beast::http::status::ok);
    EXPECT_FALSE(response->res.jsonValue.contains("PowerState"));
}

TEST(AfterGetSwitchPowerState, MappedValuesSetPowerState)
{
    constexpr std::array<std::pair<const char*, const char*>, 4> cases{
        {{"xyz.openbmc_project.State.Decorator.PowerState.State.On", "On"},
         {"xyz.openbmc_project.State.Decorator.PowerState.State.Off", "Off"},
         {"xyz.openbmc_project.State.Decorator.PowerState.State.PoweringOn",
          "PoweringOn"},
         {"xyz.openbmc_project.State.Decorator.PowerState.State.PoweringOff",
          "PoweringOff"}}};

    for (const auto& [dbusValue, expected] : cases)
    {
        auto response = std::make_shared<bmcweb::AsyncResp>();
        boost::system::error_code ec;

        afterGetSwitchPowerState(response, switchPath, ec, dbusValue);

        EXPECT_EQ(response->res.result(), boost::beast::http::status::ok);
        ASSERT_TRUE(response->res.jsonValue.contains("PowerState"))
            << "dbus value: " << dbusValue;
        EXPECT_EQ(response->res.jsonValue["PowerState"], expected)
            << "dbus value: " << dbusValue;
    }
}

TEST(AfterGetSwitchPowerStateService, EbadrOmitsPowerState)
{
    auto response = std::make_shared<bmcweb::AsyncResp>();
    boost::system::error_code ec =
        boost::system::linux_error::bad_request_descriptor;

    afterGetSwitchPowerStateService(response, switchPath, ec, {});

    EXPECT_EQ(response->res.result(), boost::beast::http::status::ok);
    EXPECT_FALSE(response->res.jsonValue.contains("PowerState"));
}

TEST(AfterGetSwitchPowerStateService, IoErrorOmitsPowerState)
{
    auto response = std::make_shared<bmcweb::AsyncResp>();
    boost::system::error_code ec =
        boost::system::errc::make_error_code(boost::system::errc::io_error);

    afterGetSwitchPowerStateService(response, switchPath, ec, {});

    EXPECT_EQ(response->res.result(), boost::beast::http::status::ok);
    EXPECT_FALSE(response->res.jsonValue.contains("PowerState"));
}

TEST(AfterGetSwitchPowerStateService, ErrorSetsInternalError)
{
    auto response = std::make_shared<bmcweb::AsyncResp>();
    boost::system::error_code ec = boost::asio::error::invalid_argument;

    afterGetSwitchPowerStateService(response, switchPath, ec, {});

    EXPECT_EQ(response->res.result(),
              boost::beast::http::status::internal_server_error);
}

TEST(AfterGetSwitchPowerStateService, EmptyObjectOmitsPowerState)
{
    auto response = std::make_shared<bmcweb::AsyncResp>();
    boost::system::error_code ec;

    afterGetSwitchPowerStateService(response, switchPath, ec, {});

    EXPECT_EQ(response->res.result(), boost::beast::http::status::ok);
    EXPECT_FALSE(response->res.jsonValue.contains("PowerState"));
}

} // namespace
} // namespace redfish
