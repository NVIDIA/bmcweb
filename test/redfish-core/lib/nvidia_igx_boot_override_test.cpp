// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION &
// AFFILIATES. All rights reserved.

#include "bmcweb_config.h"

#include "app.hpp"
#include "async_resp.hpp"
#include "http_request.hpp"
#include "http_response.hpp"
#include "nvidia_igx.hpp"
#include "systems.hpp"

#include <boost/beast/http/field.hpp>
#include <boost/beast/http/status.hpp>
#include <boost/beast/http/verb.hpp>
#include <nlohmann/json.hpp>

#include <array>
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

using boost::beast::http::status;

const std::string systemName(BMCWEB_REDFISH_SYSTEM_URI_NAME);
const std::string systemUri = "/redfish/v1/Systems/" + systemName;

// The Boot properties of an override that both PATCH handlers read, each with
// a value a client could set.
const std::array<std::pair<std::string_view, nlohmann::json>, 6> overrides{{
    {"BootSourceOverrideTarget", "Pxe"},
    {"BootSourceOverrideMode", "UEFI"},
    {"BootSourceOverrideEnabled", "Once"},
    {"UefiTargetBootSourceOverride", "PciRoot(0x0)/Pci(0x1,0x0)"},
    {"BootNext", "Boot0001"},
    {"HttpBootUri", "http://192.0.2.1/boot.efi"},
}};

// The override AllowableValues, which only the System PATCH reads.
const std::array<std::pair<std::string_view, nlohmann::json>, 2>
    allowableValues{{
        {"BootSourceOverrideTarget@Redfish.AllowableValues",
         nlohmann::json::array({"Pxe"})},
        {"BootSourceOverrideEnabled@Redfish.AllowableValues",
         nlohmann::json::array({"Once"})},
    }};

crow::Request patchRequest(const std::string& url, const std::string& body)
{
    std::error_code ec;
    crow::Request req(
        crow::Request::Body{boost::beast::http::verb::patch, url, 11, body},
        ec);
    req.addHeader(boost::beast::http::field::content_type, "application/json");
    return req;
}

// The property named by each PropertyUnknown message in res, in order.
nlohmann::json unknownProperties(crow::Response& res)
{
    nlohmann::json::array_t properties;
    for (nlohmann::json& message :
         res.jsonValue["error"]["@Message.ExtendedInfo"])
    {
        EXPECT_EQ(message["MessageId"], "Base.1.21.PropertyUnknown");
        properties.push_back(message["MessageArgs"][0]);
    }
    return properties;
}

using PatchHandler = void (*)(App&, const crow::Request&,
                              const std::shared_ptr<bmcweb::AsyncResp>&,
                              const std::string&);

// Sends a PATCH that sets only property and expects it refused. A setter would
// instead write D-Bus or, for the AllowableValues, check the BIOS privilege.
void expectPatchRefused(PatchHandler handler, const std::string& url,
                        std::string_view property, const nlohmann::json& value)
{
    SCOPED_TRACE(property);
    nlohmann::json body;
    body["Boot"][std::string(property)] = value;
    App app;
    crow::Request req = patchRequest(url, body.dump());
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();

    handler(app, req, asyncResp, systemName);

    EXPECT_EQ(asyncResp->res.result(), status::bad_request);
    EXPECT_EQ(unknownProperties(asyncResp->res),
              nlohmann::json::array({property}));
}

TEST(NvidiaIgxBootOverrideTest, PatchWithoutOverrideIsAccepted)
{
    crow::Response res;

    EXPECT_TRUE(nvidia_igx::checkBootOverridePatch(
        res, std::nullopt, std::nullopt, std::nullopt, std::nullopt,
        std::nullopt, std::nullopt));
    EXPECT_FALSE(res.jsonValue.contains("error"));
}

TEST(NvidiaIgxBootOverrideTest, PatchOfOverrideRefusedOnIgxOnly)
{
    crow::Response res;

    bool accepted = nvidia_igx::checkBootOverridePatch(
        res, "Pxe", "UEFI", "Once", "PciRoot(0x0)/Pci(0x1,0x0)", "Boot0001",
        "http://192.0.2.1/boot.efi", std::vector<std::string>{"Pxe"},
        std::vector<std::string>{"Once"});

    if constexpr (BMCWEB_NVIDIA_IGX_EROTLESS)
    {
        nlohmann::json::array_t expected;
        for (const auto& entry : overrides)
        {
            expected.emplace_back(entry.first);
        }
        for (const auto& entry : allowableValues)
        {
            expected.emplace_back(entry.first);
        }
        EXPECT_FALSE(accepted);
        EXPECT_EQ(res.result(), status::bad_request);
        EXPECT_EQ(unknownProperties(res), expected);
    }
    else
    {
        EXPECT_TRUE(accepted);
        EXPECT_FALSE(res.jsonValue.contains("error"));
    }
}

// Off IGX the handlers below go on to D-Bus, which a unit test cannot reach.

TEST(NvidiaIgxBootOverrideTest, OverrideNotReportedOnIgx)
{
    if constexpr (!BMCWEB_NVIDIA_IGX_EROTLESS)
    {
        GTEST_SKIP() << "the override is read from D-Bus";
    }
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();

    // Between them, these report every override value of a System or
    // Settings GET.
    getBootProperties(asyncResp, 0);
    getUefiPropertySettingsHost(asyncResp, true);

    EXPECT_FALSE(asyncResp->res.jsonValue.contains("Boot"));
}

TEST(NvidiaIgxBootOverrideTest, SystemPatchRefusedOnIgx)
{
    if constexpr (!BMCWEB_NVIDIA_IGX_EROTLESS)
    {
        GTEST_SKIP() << "the override is written to D-Bus";
    }
    for (const auto& [property, value] : overrides)
    {
        expectPatchRefused(handleComputerSystemPatch, systemUri, property,
                           value);
    }
    for (const auto& [property, value] : allowableValues)
    {
        expectPatchRefused(handleComputerSystemPatch, systemUri, property,
                           value);
    }
}

TEST(NvidiaIgxBootOverrideTest, SettingsPatchRefusedOnIgx)
{
    if constexpr (!BMCWEB_NVIDIA_IGX_EROTLESS)
    {
        GTEST_SKIP() << "the override is written to D-Bus";
    }
    for (const auto& [property, value] : overrides)
    {
        expectPatchRefused(handleComputerSystemSettingsPatch,
                           systemUri + "/Settings", property, value);
    }
}

} // namespace
} // namespace redfish
