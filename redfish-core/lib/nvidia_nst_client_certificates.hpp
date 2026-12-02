// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES.
// All rights reserved.
/**
 * NST client certificates: the identity the NST gateway presents when NST
 * Edge requires mutual TLS (NST specification, Certificate Management).
 *
 *   /redfish/v1/Managers/<id>/Oem/Nvidia/NST/ClientCertificates
 *       CertificateCollection: GET; POST with CertificateString and
 *       CertificateType PEM installs the certificate, 409 when one is
 *       installed (at most one client identity)
 *   /redfish/v1/Managers/<id>/Oem/Nvidia/NST/ClientCertificates/<certId>
 *       Certificate: GET, DELETE
 *
 * The collection is a GenerateCSR target (the private key is generated and
 * kept on the BMC) and its member a ReplaceCertificate target, both through
 * the CertificateService actions, and its member is listed in
 * CertificateLocations. An empty collection (the factory default) is the
 * server-authentication posture: the gateway presents no client
 * certificate. The store is the certificate manager's nvidiaNstClient
 * instance, a client type that keeps the certificate with its key and
 * accepts an installed certificate only when it matches that key.
 */
#pragma once

#include "bmcweb_config.h"

#include "app.hpp"
#include "async_resp.hpp"
#include "certificate_service.hpp"
#include "dbus_utility.hpp"
#include "error_messages.hpp"
#include "http_request.hpp"
#include "logging.hpp"
#include "nvidia_certificate_service.hpp"
#include "query.hpp"
#include "registries/privilege_registry.hpp"
#include "utils/certificate_utils.hpp"
#include "utils/collection.hpp"

#include <systemd/sd-bus.h>

#include <boost/beast/http/status.hpp>
#include <boost/beast/http/verb.hpp>
#include <boost/system/error_code.hpp>
#include <boost/url/format.hpp>
#include <boost/url/url.hpp>
#include <nlohmann/json.hpp>
#include <sdbusplus/message.hpp>
#include <sdbusplus/message/native_types.hpp>

#include <array>
#include <cerrno>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace redfish
{
namespace nst_client_certificates
{

// The certificate manager's client store for the NST identity (client type:
// one certificate, kept with its private key).
constexpr std::string_view service = nvidia::nvidia_certs::nstClientServiceName;
constexpr std::string_view path = nvidia::nvidia_certs::nstClientObjectPath;

constexpr std::string_view certificateName = "NST Client Certificate";

inline boost::urls::url collectionUrl(std::string_view managerId)
{
    return boost::urls::format(
        "/redfish/v1/Managers/{}/Oem/Nvidia/NST/ClientCertificates", managerId);
}

inline boost::urls::url memberUrl(std::string_view managerId,
                                  std::string_view certId)
{
    return boost::urls::format(
        "/redfish/v1/Managers/{}/Oem/Nvidia/NST/ClientCertificates/{}",
        managerId, certId);
}

/** The collection body without its members, which come from D-Bus. */
inline void fillCollection(nlohmann::json& json, std::string_view managerId)
{
    json["@odata.id"] = collectionUrl(managerId);
    json["@odata.type"] = "#CertificateCollection.CertificateCollection";
    json["Name"] = "NST Client Certificates Collection";
    json["Description"] = "A Collection of NST client certificate instances";
    json["@Redfish.SupportedCertificates"] = nlohmann::json::array({"PEM"});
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

inline void handleClientCertificatesGet(
    App& app, const crow::Request& req,
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& managerId)
{
    if (!checkManager(app, req, asyncResp, managerId))
    {
        return;
    }
    fillCollection(asyncResp->res.jsonValue, managerId);
    // The CSR object GenerateCSR adds carries no certificate interface and
    // is not a member.
    constexpr std::array<std::string_view, 1> interfaces{certs::certPropIntf};
    collection_util::getCollectionMembers(asyncResp, collectionUrl(managerId),
                                          interfaces, std::string(path));
}

/** A client store holds one identity: a second install is a conflict. */
inline void certificateAlreadyInstalled(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    std::string_view certId)
{
    messages::resourceAlreadyExists(asyncResp->res, "Certificate", "Id",
                                    certId.empty() ? "1" : certId);
}

inline void afterInstallClientCertificate(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& managerId, const std::string& certString,
    const boost::system::error_code& ec, sdbusplus::message::message& m,
    const std::string& objectPath)
{
    if (ec)
    {
        BMCWEB_LOG_ERROR("NST client certificate install failed: {}", ec);
        const sd_bus_error* dbusError = m.get_error();
        if (dbusError == nullptr || dbusError->name == nullptr)
        {
            messages::internalError(asyncResp->res);
            return;
        }
        if (std::string_view(dbusError->name) ==
            "xyz.openbmc_project.Certs.Error.CertificateLimitReached")
        {
            certificateAlreadyInstalled(asyncResp, "");
            return;
        }
        // InvalidCertificate (malformed, or not the key the BMC holds for
        // the pending CSR) is 400 PropertyValueIncorrect.
        handleError(dbusError->name, "", certString,
                    cert_utils::readFailureReason(m), asyncResp);
        return;
    }
    std::string certId = sdbusplus::message::object_path(objectPath).filename();
    getCertificateProperties(asyncResp, objectPath, std::string(service),
                             certId, memberUrl(managerId, certId),
                             std::string(certificateName));
}

inline void installClientCertificate(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& managerId, const std::string& certString)
{
    auto certFile = std::make_shared<CertificateFile>(certString);
    dbus::utility::async_method_call(
        asyncResp,
        [asyncResp, managerId, certString, certFile](
            const boost::system::error_code& ec, sdbusplus::message::message& m,
            const std::string& objectPath) {
            afterInstallClientCertificate(asyncResp, managerId, certString, ec,
                                          m, objectPath);
        },
        std::string(service), std::string(path), certs::certInstallIntf,
        "Install", certFile->getCertFilePath());
}

inline void afterGetInstalled(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& managerId, const std::string& certString,
    const boost::system::error_code& ec,
    const dbus::utility::MapperGetSubTreePathsResponse& certPaths)
{
    // EBADR: nothing under the store path yet, the factory default.
    if (ec && ec.value() != EBADR)
    {
        BMCWEB_LOG_ERROR("NST client certificate lookup failed: {}", ec);
        messages::internalError(asyncResp->res);
        return;
    }
    if (!certPaths.empty())
    {
        certificateAlreadyInstalled(
            asyncResp,
            sdbusplus::message::object_path(certPaths.front()).filename());
        return;
    }
    installClientCertificate(asyncResp, managerId, certString);
}

inline void handleClientCertificatesPost(
    App& app, const crow::Request& req,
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
        // getCertificateFromReqBody reports a bad CertificateType or JSON
        // body itself; an empty raw body has no message yet.
        if (asyncResp->res.result() == boost::beast::http::status::ok)
        {
            messages::unrecognizedRequestBody(asyncResp->res);
        }
        return;
    }
    // At most one client identity: a second POST is 409, before anything is
    // handed to the store (the certificate manager refuses it too).
    constexpr std::array<std::string_view, 1> interfaces{certs::certPropIntf};
    dbus::utility::getSubTreePaths(
        std::string(path), 0, interfaces,
        std::bind_front(afterGetInstalled, asyncResp, managerId, certString));
}

inline void handleClientCertificateGet(
    App& app, const crow::Request& req,
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& managerId, const std::string& certId)
{
    if (!checkManager(app, req, asyncResp, managerId))
    {
        return;
    }
    std::string objectPath =
        sdbusplus::message::object_path(std::string(path)) / certId;
    getCertificateProperties(asyncResp, objectPath, std::string(service),
                             certId, memberUrl(managerId, certId),
                             std::string(certificateName));
}

inline void handleClientCertificateDelete(
    App& app, const crow::Request& req,
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& managerId, const std::string& certId)
{
    if (!checkManager(app, req, asyncResp, managerId))
    {
        return;
    }
    deleteCertificate(asyncResp, std::string(service),
                      sdbusplus::message::object_path(std::string(path)) /
                          certId);
}

} // namespace nst_client_certificates

inline void requestRoutesNvidiaNstClientCertificates(App& app)
{
    BMCWEB_ROUTE(
        app, "/redfish/v1/Managers/<str>/Oem/Nvidia/NST/ClientCertificates/")
        .privileges(redfish::privileges::getCertificateCollection)
        .methods(boost::beast::http::verb::get)(std::bind_front(
            nst_client_certificates::handleClientCertificatesGet,
            std::ref(app)));

    BMCWEB_ROUTE(
        app, "/redfish/v1/Managers/<str>/Oem/Nvidia/NST/ClientCertificates/")
        .privileges(redfish::privileges::postCertificateCollection)
        .methods(boost::beast::http::verb::post)(std::bind_front(
            nst_client_certificates::handleClientCertificatesPost,
            std::ref(app)));

    BMCWEB_ROUTE(
        app,
        "/redfish/v1/Managers/<str>/Oem/Nvidia/NST/ClientCertificates/<str>/")
        .privileges(redfish::privileges::getCertificate)
        .methods(boost::beast::http::verb::get)(
            std::bind_front(nst_client_certificates::handleClientCertificateGet,
                            std::ref(app)));

    BMCWEB_ROUTE(
        app,
        "/redfish/v1/Managers/<str>/Oem/Nvidia/NST/ClientCertificates/<str>/")
        .privileges(redfish::privileges::deleteCertificate)
        .methods(boost::beast::http::verb::delete_)(std::bind_front(
            nst_client_certificates::handleClientCertificateDelete,
            std::ref(app)));
}

} // namespace redfish
