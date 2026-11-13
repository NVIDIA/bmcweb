// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES.
// All rights reserved.
#pragma once

#include "bmcweb_config.h"

#include "app.hpp"
#include "async_resp.hpp"
#include "certificate_service.hpp"
#include "dbus_utility.hpp"
#include "error_messages.hpp"
#include "http_request.hpp"
#include "logging.hpp"
#include "query.hpp"
#include "registries/privilege_registry.hpp"
#include "utils/certificate_utils.hpp"
#include "utils/collection.hpp"

#include <systemd/sd-bus.h>

#include <boost/beast/http/verb.hpp>
#include <boost/system/error_code.hpp>
#include <boost/url/format.hpp>
#include <boost/url/url.hpp>
#include <nlohmann/json.hpp>
#include <sdbusplus/message.hpp>
#include <sdbusplus/message/native_types.hpp>

#include <array>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace redfish
{
namespace security_policy
{

/** A certificate manager authority store: the certificates the manager trusts
 *  when it is the TLS client (SecurityPolicy TLS/Client). */
struct TrustStore
{
    std::string_view service;
    std::string_view path;
};

constexpr std::string_view trustedCertificateName = "Trusted Certificate";

inline boost::urls::url trustedCertificatesUrl(std::string_view managerId)
{
    return boost::urls::format(
        "/redfish/v1/Managers/{}/SecurityPolicy/TLS/Client/TrustedCertificates",
        managerId);
}

inline boost::urls::url trustedCertificateUrl(std::string_view managerId,
                                              std::string_view certId)
{
    return boost::urls::format(
        "/redfish/v1/Managers/{}/SecurityPolicy/TLS/Client/TrustedCertificates/{}",
        managerId, certId);
}

inline void fillSecurityPolicy(nlohmann::json& json, std::string_view managerId)
{
    json["@odata.id"] = boost::urls::format(
        "/redfish/v1/Managers/{}/SecurityPolicy", managerId);
    json["@odata.type"] = "#SecurityPolicy.v1_0_0.SecurityPolicy";
    json["Id"] = "SecurityPolicy";
    json["Name"] = "Security Policy";
    json["TLS"]["Client"]["TrustedCertificates"]["@odata.id"] =
        trustedCertificatesUrl(managerId);
}

inline bool checkManager(App& app, const crow::Request& req,
                         const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
                         const std::string& managerId)
{
    if (!redfish::setUpRedfishRoute(app, req, asyncResp))
    {
        return false;
    }
    if (managerId != BMCWEB_REDFISH_MANAGER_URI_NAME)
    {
        messages::resourceNotFound(asyncResp->res, "Manager", managerId);
        return false;
    }
    return true;
}

inline void handleSecurityPolicyGet(
    App& app, const crow::Request& req,
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& managerId)
{
    if (!checkManager(app, req, asyncResp, managerId))
    {
        return;
    }
    fillSecurityPolicy(asyncResp->res.jsonValue, managerId);
}

inline void handleTrustedCertificatesGet(
    const TrustStore& store, App& app, const crow::Request& req,
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& managerId)
{
    if (!checkManager(app, req, asyncResp, managerId))
    {
        return;
    }
    boost::urls::url collection = trustedCertificatesUrl(managerId);
    asyncResp->res.jsonValue["@odata.id"] = collection;
    asyncResp->res.jsonValue["@odata.type"] =
        "#CertificateCollection.CertificateCollection";
    asyncResp->res.jsonValue["Name"] = "Trusted Certificates Collection";
    asyncResp->res.jsonValue["@Redfish.SupportedCertificates"] = {"PEM"};

    constexpr std::array<std::string_view, 1> interfaces{certs::certPropIntf};
    collection_util::getCollectionMembers(asyncResp, collection, interfaces,
                                          std::string(store.path));
}

inline void afterInstallTrustedCertificate(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& service, const std::string& managerId,
    const std::string& certString, const boost::system::error_code& ec,
    sdbusplus::message::message& m, const std::string& objectPath)
{
    if (ec)
    {
        BMCWEB_LOG_ERROR("Trusted TLS certificate install failed: {}", ec);
        const sd_bus_error* dbusError = m.get_error();
        if (dbusError != nullptr && dbusError->name != nullptr)
        {
            handleError(dbusError->name, "", certString,
                        cert_utils::readFailureReason(m), asyncResp);
            return;
        }
        messages::internalError(asyncResp->res);
        return;
    }
    std::string certId = sdbusplus::message::object_path(objectPath).filename();
    getCertificateProperties(asyncResp, objectPath, service, certId,
                             trustedCertificateUrl(managerId, certId),
                             std::string(trustedCertificateName));
}

inline void handleTrustedCertificatesPost(
    const TrustStore& store, App& app, const crow::Request& req,
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& managerId)
{
    if (!checkManager(app, req, asyncResp, managerId))
    {
        return;
    }
    std::string certString = getCertificateFromReqBody(asyncResp, req);
    if (certString.empty())
    {
        BMCWEB_LOG_ERROR("Cannot get certificate from request body.");
        messages::unrecognizedRequestBody(asyncResp->res);
        return;
    }

    auto certFile = std::make_shared<CertificateFile>(certString);
    std::string service(store.service);
    dbus::utility::async_method_call(
        asyncResp,
        [asyncResp, service, managerId, certString, certFile](
            const boost::system::error_code& ec, sdbusplus::message::message& m,
            const std::string& objectPath) {
            afterInstallTrustedCertificate(asyncResp, service, managerId,
                                           certString, ec, m, objectPath);
        },
        service, std::string(store.path), certs::certInstallIntf, "Install",
        certFile->getCertFilePath());
}

inline void handleTrustedCertificateGet(
    const TrustStore& store, App& app, const crow::Request& req,
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& managerId, const std::string& certId)
{
    if (!checkManager(app, req, asyncResp, managerId))
    {
        return;
    }
    std::string objectPath =
        sdbusplus::message::object_path(std::string(store.path)) / certId;
    getCertificateProperties(asyncResp, objectPath, std::string(store.service),
                             certId, trustedCertificateUrl(managerId, certId),
                             std::string(trustedCertificateName));
}

inline void handleTrustedCertificateDelete(
    const TrustStore& store, App& app, const crow::Request& req,
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& managerId, const std::string& certId)
{
    if (!checkManager(app, req, asyncResp, managerId))
    {
        return;
    }
    deleteCertificate(asyncResp, std::string(store.service),
                      sdbusplus::message::object_path(std::string(store.path)) /
                          certId);
}

} // namespace security_policy

/** Manager SecurityPolicy with TLS/Client/TrustedCertificates backed by
 *  tlsClientTrust. The caller owns the store; TLS/Server and the revoked
 *  certificate collections are not provided. */
inline void requestRoutesSecurityPolicy(
    App& app, const security_policy::TrustStore& tlsClientTrust)
{
    BMCWEB_ROUTE(app, "/redfish/v1/Managers/<str>/SecurityPolicy/")
        .privileges(redfish::privileges::getSecurityPolicy)
        .methods(boost::beast::http::verb::get)(std::bind_front(
            security_policy::handleSecurityPolicyGet, std::ref(app)));

    BMCWEB_ROUTE(
        app,
        "/redfish/v1/Managers/<str>/SecurityPolicy/TLS/Client/TrustedCertificates/")
        .privileges(redfish::privileges::getCertificateCollection)
        .methods(boost::beast::http::verb::get)(
            std::bind_front(security_policy::handleTrustedCertificatesGet,
                            tlsClientTrust, std::ref(app)));

    BMCWEB_ROUTE(
        app,
        "/redfish/v1/Managers/<str>/SecurityPolicy/TLS/Client/TrustedCertificates/")
        .privileges(redfish::privileges::postCertificateCollection)
        .methods(boost::beast::http::verb::post)(
            std::bind_front(security_policy::handleTrustedCertificatesPost,
                            tlsClientTrust, std::ref(app)));

    BMCWEB_ROUTE(
        app,
        "/redfish/v1/Managers/<str>/SecurityPolicy/TLS/Client/TrustedCertificates/<str>/")
        .privileges(redfish::privileges::getCertificate)
        .methods(boost::beast::http::verb::get)(
            std::bind_front(security_policy::handleTrustedCertificateGet,
                            tlsClientTrust, std::ref(app)));

    BMCWEB_ROUTE(
        app,
        "/redfish/v1/Managers/<str>/SecurityPolicy/TLS/Client/TrustedCertificates/<str>/")
        .privileges(redfish::privileges::deleteCertificate)
        .methods(boost::beast::http::verb::delete_)(
            std::bind_front(security_policy::handleTrustedCertificateDelete,
                            tlsClientTrust, std::ref(app)));
}

} // namespace redfish
