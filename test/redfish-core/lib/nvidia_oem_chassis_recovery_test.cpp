// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES.
// All rights reserved.

#include "async_resp.hpp"
#include "http_response.hpp"
#include "nvidia_oem_chassis_recovery.hpp"

#include <boost/beast/http/status.hpp>
#include <boost/system/errc.hpp>
#include <nlohmann/json.hpp>

#include <memory>
#include <string>

#include <gtest/gtest.h>

namespace redfish
{
namespace
{

using nvidia_oem_chassis_recovery::handleSetRecoveryModeError;
using nvidia_oem_chassis_recovery::handleSetRecoveryModeSuccess;

const std::string chassisId = "HGX_GPU_0";

std::string messageId(const nlohmann::json& info)
{
    EXPECT_TRUE(info.is_array());
    EXPECT_EQ(info.size(), 1U);
    if (!info.is_array() || info.empty())
    {
        return {};
    }
    return info[0].value("MessageId", "");
}

TEST(NvidiaOemChassisRecovery, SuccessWhileOffAsksForPowerOn)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    handleSetRecoveryModeSuccess(
        asyncResp, chassisId, {},
        "xyz.openbmc_project.State.Chassis.PowerState.Off");

    EXPECT_EQ(asyncResp->res.result(), boost::beast::http::status::ok);
    EXPECT_FALSE(asyncResp->res.jsonValue.contains("error"));
    const nlohmann::json& info =
        asyncResp->res.jsonValue["@Message.ExtendedInfo"];
    EXPECT_EQ(messageId(info), "NvidiaUpdate.1.3.ForceRecoveryPowerOnRequired");
    EXPECT_EQ(info[0]["MessageArgs"][0], chassisId);
    EXPECT_EQ(info[0]["MessageSeverity"], "OK");
}

TEST(NvidiaOemChassisRecovery, SuccessOtherwiseIsSuccess)
{
    for (const char* state :
         {"xyz.openbmc_project.State.Chassis.PowerState.On",
          "xyz.openbmc_project.State.Chassis.PowerState.TransitioningToOff",
          ""})
    {
        auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
        handleSetRecoveryModeSuccess(asyncResp, chassisId, {}, state);
        EXPECT_EQ(asyncResp->res.result(), boost::beast::http::status::ok)
            << state;
        EXPECT_EQ(messageId(asyncResp->res.jsonValue["@Message.ExtendedInfo"]),
                  "Base.1.19.Success")
            << state;
    }

    // The power state could not be read: the request still succeeded.
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    handleSetRecoveryModeSuccess(
        asyncResp, chassisId,
        boost::system::errc::make_error_code(boost::system::errc::io_error),
        "xyz.openbmc_project.State.Chassis.PowerState.Off");
    EXPECT_EQ(asyncResp->res.result(), boost::beast::http::status::ok);
    EXPECT_EQ(messageId(asyncResp->res.jsonValue["@Message.ExtendedInfo"]),
              "Base.1.19.Success");
}

TEST(NvidiaOemChassisRecovery, ResourceNotFoundAsksForPowerOff)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    handleSetRecoveryModeError(
        asyncResp, chassisId,
        "xyz.openbmc_project.Common.Error.ResourceNotFound");

    EXPECT_EQ(asyncResp->res.result(), boost::beast::http::status::conflict);
    const nlohmann::json& info =
        asyncResp->res.jsonValue["error"]["@Message.ExtendedInfo"];
    EXPECT_EQ(messageId(info),
              "NvidiaUpdate.1.3.ForceRecoveryPowerOffRequired");
    EXPECT_EQ(info[0]["MessageArgs"][0], chassisId);
    EXPECT_EQ(info[0]["MessageSeverity"], "Warning");
}

TEST(NvidiaOemChassisRecovery, OtherErrorsAreInternalErrors)
{
    for (const char* name :
         {"", "xyz.openbmc_project.Common.Error.InternalFailure",
          "xyz.openbmc_project.Common.Error.Unavailable",
          "org.freedesktop.DBus.Error.UnknownMethod"})
    {
        auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
        handleSetRecoveryModeError(asyncResp, chassisId, name);
        EXPECT_EQ(asyncResp->res.result(),
                  boost::beast::http::status::internal_server_error)
            << name;
    }
}

} // namespace
} // namespace redfish
