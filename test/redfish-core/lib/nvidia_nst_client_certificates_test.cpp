// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES.
// All rights reserved.

#include "bmcweb_config.h"

#include "app.hpp"
#include "async_resp.hpp"
#include "http_request.hpp"
#include "http_response.hpp"
#include "nvidia_nst_client_certificates.hpp"

#include <boost/beast/http/status.hpp>
#include <boost/beast/http/verb.hpp>
#include <nlohmann/json.hpp>

#include <memory>
#include <string>
#include <string_view>
#include <system_error>

#include <gtest/gtest.h>

namespace redfish::nst_client_certificates
{
namespace
{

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

TEST(NvidiaNstClientCertificates, Urls)
{
    EXPECT_EQ(collectionUrl("BMC_0").buffer(),
              "/redfish/v1/Managers/BMC_0/Oem/Nvidia/NST/ClientCertificates");
    EXPECT_EQ(memberUrl("BMC_0", "1").buffer(),
              "/redfish/v1/Managers/BMC_0/Oem/Nvidia/NST/ClientCertificates/1");
}

TEST(NvidiaNstClientCertificates, StoreIsTheNstClientStore)
{
    EXPECT_EQ(service, "xyz.openbmc_project.Certs.Manager.Client.NstClient");
    EXPECT_EQ(path, "/xyz/openbmc_project/certs/client/nstClient");
}

TEST(NvidiaNstClientCertificates, CollectionBody)
{
    nlohmann::json json;
    fillCollection(json, "BMC_0");
    EXPECT_EQ(json["@odata.id"],
              "/redfish/v1/Managers/BMC_0/Oem/Nvidia/NST/ClientCertificates");
    EXPECT_EQ(json["@odata.type"],
              "#CertificateCollection.CertificateCollection");
    // the mockup's text (dgx/redfish!1782)
    EXPECT_EQ(json["Name"], "NST Client Certificates Collection");
    EXPECT_EQ(json["Description"],
              "A Collection of NST client certificate instances");
    EXPECT_EQ(json["@Redfish.SupportedCertificates"],
              nlohmann::json::array({"PEM"}));
    EXPECT_FALSE(json.contains("Members")); // from D-Bus, not the body
}

TEST(NvidiaNstClientCertificates, SecondCertificateIsAConflict)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    certificateAlreadyInstalled(asyncResp, "1");
    EXPECT_EQ(asyncResp->res.result(), boost::beast::http::status::conflict);
    EXPECT_TRUE(hasMessage(asyncResp->res, "ResourceAlreadyExists"));
}

// Every route answers 404 for another manager id before it reaches D-Bus.
TEST(NvidiaNstClientCertificatesHandlers, EveryRouteRejectsAnUnknownManager)
{
    App app;
    const std::string manager(unknownManager);
    const std::string collection = "/redfish/v1/Managers/" + manager +
                                   "/Oem/Nvidia/NST/ClientCertificates/";

    auto expectNotFound = [](const crow::Response& res) {
        EXPECT_EQ(res.result(), boost::beast::http::status::not_found);
        EXPECT_TRUE(hasMessage(res, "ResourceNotFound"));
    };
    {
        crow::Request req =
            makeRequest(boost::beast::http::verb::get, collection);
        auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
        handleClientCertificatesGet(app, req, asyncResp, manager);
        expectNotFound(asyncResp->res);
    }
    {
        crow::Request req = makeRequest(
            boost::beast::http::verb::post, collection,
            R"({"CertificateString": "PEM", "CertificateType": "PEM"})");
        auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
        handleClientCertificatesPost(app, req, asyncResp, manager);
        expectNotFound(asyncResp->res);
    }
    {
        crow::Request req =
            makeRequest(boost::beast::http::verb::get, collection + "1");
        auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
        handleClientCertificateGet(app, req, asyncResp, manager, "1");
        expectNotFound(asyncResp->res);
    }
    {
        crow::Request req =
            makeRequest(boost::beast::http::verb::delete_, collection + "1");
        auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
        handleClientCertificateDelete(app, req, asyncResp, manager, "1");
        expectNotFound(asyncResp->res);
    }
}

TEST(NvidiaNstClientCertificatesHandlers, PostWithoutACertificateIsRejected)
{
    App app;
    const std::string manager(BMCWEB_REDFISH_MANAGER_URI_NAME);
    crow::Request req = makeRequest(boost::beast::http::verb::post,
                                    "/redfish/v1/Managers/" + manager +
                                        "/Oem/Nvidia/NST/ClientCertificates/");
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    handleClientCertificatesPost(app, req, asyncResp, manager);
    EXPECT_EQ(asyncResp->res.result(), boost::beast::http::status::bad_request);
    EXPECT_TRUE(hasMessage(asyncResp->res, "UnrecognizedRequestBody"));
}

TEST(NvidiaNstClientCertificatesHandlers, PostAcceptsPemOnly)
{
    App app;
    const std::string manager(BMCWEB_REDFISH_MANAGER_URI_NAME);
    crow::Request req = makeRequest(
        boost::beast::http::verb::post,
        "/redfish/v1/Managers/" + manager +
            "/Oem/Nvidia/NST/ClientCertificates/",
        R"({"CertificateString": "PEM", "CertificateType": "PKCS7"})");
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    handleClientCertificatesPost(app, req, asyncResp, manager);
    EXPECT_EQ(asyncResp->res.result(), boost::beast::http::status::bad_request);
    EXPECT_TRUE(hasMessage(asyncResp->res, "PropertyValueNotInList"));
    EXPECT_FALSE(hasMessage(asyncResp->res, "UnrecognizedRequestBody"));
}

} // namespace
} // namespace redfish::nst_client_certificates
