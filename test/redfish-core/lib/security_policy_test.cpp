// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES.
// All rights reserved.

#include "bmcweb_config.h"

#include "app.hpp"
#include "async_resp.hpp"
#include "http_request.hpp"
#include "http_response.hpp"
#include "security_policy.hpp"

#include <boost/beast/http/status.hpp>
#include <boost/beast/http/verb.hpp>
#include <boost/url/url.hpp>
#include <nlohmann/json.hpp>

#include <memory>
#include <string>
#include <string_view>
#include <system_error>

#include <gtest/gtest.h>

namespace redfish::security_policy
{
namespace
{

constexpr TrustStore testStore{
    .service = "xyz.openbmc_project.Certs.Manager.Authority.TruststoreTest",
    .path = "/xyz/openbmc_project/certs/authority/truststoreTest"};

constexpr std::string_view unknownManager = "not_this_manager";

crow::Request makeRequest(boost::beast::http::verb verb,
                          std::string_view target, std::string_view body = "")
{
    std::error_code ec;
    crow::Request req(
        crow::Request::Body{verb, std::string(target), 11, std::string(body)},
        ec);
    req.addHeader("Content-Type", "application/json");
    return req;
}

bool hasMessage(const crow::Response& res, std::string_view messageId)
{
    return res.jsonValue.dump().find(messageId) != std::string::npos;
}

TEST(SecurityPolicy, BodyLinksTlsClientTrustedCertificates)
{
    nlohmann::json json;
    fillSecurityPolicy(json, "bmc");

    EXPECT_EQ(json["@odata.id"], "/redfish/v1/Managers/bmc/SecurityPolicy");
    EXPECT_EQ(json["@odata.type"], "#SecurityPolicy.v1_0_0.SecurityPolicy");
    EXPECT_EQ(json["Id"], "SecurityPolicy");
    EXPECT_EQ(json["Name"], "Security Policy");
    EXPECT_EQ(
        json["TLS"]["Client"]["TrustedCertificates"]["@odata.id"],
        "/redfish/v1/Managers/bmc/SecurityPolicy/TLS/Client/TrustedCertificates");
    EXPECT_FALSE(json["TLS"].contains("Server"));
    EXPECT_FALSE(json["TLS"]["Client"].contains("RevokedCertificates"));
    EXPECT_FALSE(json["TLS"]["Client"].contains("VerifyCertificate"));
}

TEST(SecurityPolicy, TrustedCertificateUrls)
{
    EXPECT_EQ(
        trustedCertificatesUrl("bmc").buffer(),
        "/redfish/v1/Managers/bmc/SecurityPolicy/TLS/Client/TrustedCertificates");
    EXPECT_EQ(
        trustedCertificateUrl("bmc", "1").buffer(),
        "/redfish/v1/Managers/bmc/SecurityPolicy/TLS/Client/TrustedCertificates/1");
}

TEST(SecurityPolicyHandlers, GetOnThisManagerReturnsTheResource)
{
    App app;
    const std::string manager(BMCWEB_REDFISH_MANAGER_URI_NAME);
    crow::Request req =
        makeRequest(boost::beast::http::verb::get,
                    "/redfish/v1/Managers/" + manager + "/SecurityPolicy/");
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    handleSecurityPolicyGet(app, req, asyncResp, manager);
    EXPECT_EQ(asyncResp->res.result(), boost::beast::http::status::ok);
    EXPECT_EQ(asyncResp->res.jsonValue["Id"], "SecurityPolicy");
    EXPECT_EQ(asyncResp->res.jsonValue["TLS"]["Client"]["TrustedCertificates"]
                                      ["@odata.id"],
              std::string(trustedCertificatesUrl(manager).buffer()));
}

// Every route answers 404 for another manager id before it reaches D-Bus.
TEST(SecurityPolicyHandlers, EveryRouteRejectsAnUnknownManager)
{
    App app;
    const std::string manager(unknownManager);
    const std::string base =
        "/redfish/v1/Managers/" + manager + "/SecurityPolicy/";
    const std::string collection = base + "TLS/Client/TrustedCertificates/";

    auto expectNotFound = [](const crow::Response& res) {
        EXPECT_EQ(res.result(), boost::beast::http::status::not_found);
        EXPECT_TRUE(hasMessage(res, "ResourceNotFound"));
    };

    {
        crow::Request req = makeRequest(boost::beast::http::verb::get, base);
        auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
        handleSecurityPolicyGet(app, req, asyncResp, manager);
        expectNotFound(asyncResp->res);
    }
    {
        crow::Request req =
            makeRequest(boost::beast::http::verb::get, collection);
        auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
        handleTrustedCertificatesGet(testStore, app, req, asyncResp, manager);
        expectNotFound(asyncResp->res);
    }
    {
        crow::Request req = makeRequest(
            boost::beast::http::verb::post, collection,
            R"({"CertificateString": "PEM", "CertificateType": "PEM"})");
        auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
        handleTrustedCertificatesPost(testStore, app, req, asyncResp, manager);
        expectNotFound(asyncResp->res);
    }
    {
        crow::Request req =
            makeRequest(boost::beast::http::verb::get, collection + "1");
        auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
        handleTrustedCertificateGet(testStore, app, req, asyncResp, manager,
                                    "1");
        expectNotFound(asyncResp->res);
    }
    {
        crow::Request req =
            makeRequest(boost::beast::http::verb::delete_, collection + "1");
        auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
        handleTrustedCertificateDelete(testStore, app, req, asyncResp, manager,
                                       "1");
        expectNotFound(asyncResp->res);
    }
}

TEST(SecurityPolicyHandlers, PostWithoutACertificateIsRejected)
{
    App app;
    const std::string manager(BMCWEB_REDFISH_MANAGER_URI_NAME);
    crow::Request req =
        makeRequest(boost::beast::http::verb::post,
                    "/redfish/v1/Managers/" + manager +
                        "/SecurityPolicy/TLS/Client/TrustedCertificates/");
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    handleTrustedCertificatesPost(testStore, app, req, asyncResp, manager);
    EXPECT_EQ(asyncResp->res.result(), boost::beast::http::status::bad_request);
    EXPECT_TRUE(hasMessage(asyncResp->res, "UnrecognizedRequestBody"));
}

TEST(SecurityPolicyHandlers, PostAcceptsPemOnly)
{
    App app;
    const std::string manager(BMCWEB_REDFISH_MANAGER_URI_NAME);
    crow::Request req = makeRequest(
        boost::beast::http::verb::post,
        "/redfish/v1/Managers/" + manager +
            "/SecurityPolicy/TLS/Client/TrustedCertificates/",
        R"({"CertificateString": "PEM", "CertificateType": "PKCS7"})");
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    handleTrustedCertificatesPost(testStore, app, req, asyncResp, manager);
    EXPECT_EQ(asyncResp->res.result(), boost::beast::http::status::bad_request);
    EXPECT_TRUE(hasMessage(asyncResp->res, "PropertyValueNotInList"));
}

} // namespace
} // namespace redfish::security_policy
