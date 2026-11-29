// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES.
// All rights reserved.

#include "bmcweb_config.h"

#include "app.hpp"
#include "async_resp.hpp"
#include "generated/enums/leak_detector.hpp"
#include "http_request.hpp"
#include "http_response.hpp"
#include "nvidia_leak_detector.hpp"

#include <boost/beast/http/status.hpp>
#include <boost/beast/http/verb.hpp>
#include <nlohmann/json.hpp>

#include <memory>
#include <string>
#include <system_error>

#include <gtest/gtest.h>

namespace redfish
{
namespace
{

TEST(LeakDetectorReaction, NoneAndForceOffRemainAllowed)
{
    for (const char* property : {"CriticalReactionType", "WarningReactionType"})
    {
        for (const std::string value : {"None", "ForceOff"})
        {
            auto response = std::make_shared<bmcweb::AsyncResp>();
            EXPECT_TRUE(nvidia::validateLeakDetectorReactionType(
                response->res, value, property));
            EXPECT_TRUE(response->res.jsonValue.empty());
        }
    }
}

TEST(LeakDetectorReaction, GracefulShutdownFollowsBuildOption)
{
    for (const char* property : {"CriticalReactionType", "WarningReactionType"})
    {
        auto response = std::make_shared<bmcweb::AsyncResp>();
        EXPECT_EQ(nvidia::validateLeakDetectorReactionType(
                      response->res, "GracefulShutdown", property),
                  BMCWEB_REDFISH_LEAK_DETECTOR_GRACEFUL_SHUTDOWN);
        if constexpr (BMCWEB_REDFISH_LEAK_DETECTOR_GRACEFUL_SHUTDOWN)
        {
            EXPECT_TRUE(response->res.jsonValue.empty());
        }
        else
        {
            EXPECT_EQ(response->res.result(),
                      boost::beast::http::status::bad_request);
            const auto& info =
                response->res
                    .jsonValue[std::string(property) + "@Message.ExtendedInfo"];
            ASSERT_TRUE(info.is_array());
            ASSERT_EQ(info.size(), 1);
            const auto& message = info[0];
            EXPECT_EQ(message["MessageArgs"],
                      nlohmann::json::array({"GracefulShutdown", property}));
            const std::string id = message["MessageId"].get<std::string>();
            EXPECT_TRUE(id.ends_with(".PropertyValueNotInList"));
        }
    }
}

TEST(LeakDetectorReaction, UnknownValuesRemainRejected)
{
    for (const char* property : {"CriticalReactionType", "WarningReactionType"})
    {
        for (const std::string value : {"gracefulshutdown", "Invalid", ""})
        {
            auto response = std::make_shared<bmcweb::AsyncResp>();
            EXPECT_FALSE(nvidia::validateLeakDetectorReactionType(
                response->res, value, property));
            EXPECT_EQ(response->res.result(),
                      boost::beast::http::status::bad_request);
            const auto& info =
                response->res
                    .jsonValue[std::string(property) + "@Message.ExtendedInfo"];
            ASSERT_TRUE(info.is_array());
            ASSERT_EQ(info.size(), 1);
            EXPECT_EQ(info[0]["MessageArgs"],
                      nlohmann::json::array({value, property}));
        }
    }
}

// Exercise the PATCH handler with a valid companion field and delay so that
// rejection must happen before policy lookup or partial updates.
void expectRejectedLeakDetectorPatch(const char* property)
{
    for (const std::string value : {"Invalid", "GracefulShutdown"})
    {
        if (value == "GracefulShutdown" &&
            BMCWEB_REDFISH_LEAK_DETECTOR_GRACEFUL_SHUTDOWN)
        {
            continue;
        }
        nlohmann::json body = {{"CriticalReactionType", "ForceOff"},
                               {"WarningReactionType", "None"},
                               {"ReactionDelaySeconds", 5}};
        body[property] = value;
        std::error_code ec;
        crow::Request req(
            crow::Request::Body{
                boost::beast::http::verb::patch,
                "/redfish/v1/Chassis/Chassis_0/LeakDetectors/Leak_0/", 11,
                body.dump()},
            ec);
        ASSERT_FALSE(ec);
        req.addHeader("Content-Type", "application/json");
        App app;
        auto response = std::make_shared<bmcweb::AsyncResp>();
        handleLeakDetectorPatch(app, req, response, "Chassis_0", "Leak_0");
        EXPECT_EQ(response->res.result(),
                  boost::beast::http::status::bad_request);
        const auto& info =
            response->res
                .jsonValue[std::string(property) + "@Message.ExtendedInfo"];
        ASSERT_TRUE(info.is_array());
        ASSERT_EQ(info.size(), 1);
        EXPECT_EQ(info[0]["MessageArgs"],
                  nlohmann::json::array({value, property}));
    }
}

TEST(LeakDetectorPatch, RejectedCriticalDoesNotApplyCompanionFields)
{
    expectRejectedLeakDetectorPatch("CriticalReactionType");
}

TEST(LeakDetectorPatch, RejectedWarningDoesNotApplyCompanionFields)
{
    expectRejectedLeakDetectorPatch("WarningReactionType");
}

TEST(LeakDetectorReaction, StoredGracefulShutdownRemainsReadable)
{
    // A platform disabling new writes must still report an existing setting.
    EXPECT_EQ(translateReactionTypeString("GracefulShutdown"),
              leak_detector::ReactionType::GracefulShutdown);
}

} // namespace
} // namespace redfish
