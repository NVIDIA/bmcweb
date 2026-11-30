// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright NVIDIA Authors
#pragma once

#include "bmcweb_config.h"

#include "async_resp.hpp"
#include "error_messages.hpp"
#include "http/utility.hpp"
#include "logging.hpp"

#include <boost/system/result.hpp>
#include <boost/url/format.hpp>
#include <boost/url/parse.hpp>
#include <boost/url/url.hpp>
#include <boost/url/url_view.hpp>
#include <boost/url/url_view_base.hpp>
#include <sdbusplus/message/native_types.hpp>

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace redfish::nvidia
{
namespace nvidia_certs
{
// The certificate manager's TLS client trust store: the CAs the BMC trusts
// when it is the TLS client (SecurityPolicy TLS/Client/TrustedCertificates).
constexpr const char* tlsClientTrustServiceName =
    "xyz.openbmc_project.Certs.Manager.Authority.TruststoreTlsClient";
constexpr const char* tlsClientTrustObjectPath =
    "/xyz/openbmc_project/certs/authority/truststoreTlsClient";

// The certificate manager's NST client store: the certificate, with its key,
// the NST gateway presents when NST Edge requires mutual TLS
// (Managers/<id>/Oem/Nvidia/NST/ClientCertificates).
constexpr const char* nstClientServiceName =
    "xyz.openbmc_project.Certs.Manager.Client.NstClient";
constexpr const char* nstClientObjectPath =
    "/xyz/openbmc_project/certs/client/nstClient";

/** A certificate manager store behind an NVIDIA-added certificate URI. */
struct Store
{
    std::string service;
    sdbusplus::object_path path;
    std::string name;
};

/**
 * The Redfish URI of a member of an NVIDIA-added certificate store, for
 * CertificateLocations; nullopt for any other store or a store whose routes
 * are not built.
 */
inline std::optional<boost::urls::url> certificateUrl(
    const sdbusplus::object_path& parent, std::string_view certId)
{
    if constexpr (BMCWEB_NVIDIA_NST_SECURITY_POLICY)
    {
        if (parent == sdbusplus::object_path(tlsClientTrustObjectPath))
        {
            return boost::urls::format(
                "/redfish/v1/Managers/{}/SecurityPolicy/TLS/Client/TrustedCertificates/{}",
                BMCWEB_REDFISH_MANAGER_URI_NAME, certId);
        }
    }
    if constexpr (BMCWEB_NVIDIA_NST_CLIENT_CERTIFICATES)
    {
        if (parent == sdbusplus::object_path(nstClientObjectPath))
        {
            return boost::urls::format(
                "/redfish/v1/Managers/{}/Oem/Nvidia/NST/ClientCertificates/{}",
                BMCWEB_REDFISH_MANAGER_URI_NAME, certId);
        }
    }
    return std::nullopt;
}

/**
 * The store behind a ReplaceCertificate CertificateUri that names a member
 * of an NVIDIA-added collection; id is set to the member's id. nullopt for
 * any other URI.
 */
inline std::optional<Store> replaceTarget(const boost::urls::url_view_base& url,
                                          std::string& id)
{
    if constexpr (BMCWEB_NVIDIA_NST_SECURITY_POLICY)
    {
        if (crow::utility::readUrlSegments(
                url, "redfish", "v1", "Managers",
                BMCWEB_REDFISH_MANAGER_URI_NAME, "SecurityPolicy", "TLS",
                "Client", "TrustedCertificates", std::ref(id)))
        {
            return Store{tlsClientTrustServiceName,
                         sdbusplus::object_path(tlsClientTrustObjectPath),
                         "Trusted Certificate"};
        }
    }
    if constexpr (BMCWEB_NVIDIA_NST_CLIENT_CERTIFICATES)
    {
        if (crow::utility::readUrlSegments(
                url, "redfish", "v1", "Managers",
                BMCWEB_REDFISH_MANAGER_URI_NAME, "Oem", "Nvidia", "NST",
                "ClientCertificates", std::ref(id)))
        {
            return Store{nstClientServiceName,
                         sdbusplus::object_path(nstClientObjectPath),
                         "NST Client Certificate"};
        }
    }
    return std::nullopt;
}

/**
 * The store behind a GenerateCSR CertificateCollection that names an
 * NVIDIA-added collection whose store generates and keeps the private key:
 * the NST client certificates. The CA trust collection is no CSR target.
 * nullopt for any other URI.
 */
inline std::optional<Store> csrTarget(const boost::urls::url_view_base& url)
{
    if constexpr (BMCWEB_NVIDIA_NST_CLIENT_CERTIFICATES)
    {
        if (crow::utility::readUrlSegments(
                url, "redfish", "v1", "Managers",
                BMCWEB_REDFISH_MANAGER_URI_NAME, "Oem", "Nvidia", "NST",
                "ClientCertificates"))
        {
            return Store{nstClientServiceName,
                         sdbusplus::object_path(nstClientObjectPath),
                         "NST Client Certificate"};
        }
    }
    return std::nullopt;
}
} // namespace nvidia_certs

/** csrTarget for the CertificateCollection URI a GenerateCSR request names
 *  (a string, as the action reads it); a URI that does not parse is none. */
inline std::optional<nvidia_certs::Store> nvidiaCsrTarget(
    std::string_view certificateCollection)
{
    boost::system::result<boost::urls::url_view> url =
        boost::urls::parse_relative_ref(certificateCollection);
    if (!url)
    {
        return std::nullopt;
    }
    return nvidia_certs::csrTarget(*url);
}

inline bool handleNvidiaCertError(
    const std::string_view dbusErrorName, const std::string& certificate,
    const std::string& reason,
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp)
{
    if (dbusErrorName ==
        "xyz.openbmc_project.Certs.Error.CertificateAlreadyExists")
    {
        messages::resourceAlreadyExists(asyncResp->res, "Certificate",
                                        "CertificateString", certificate);
        return true;
    }
    if (dbusErrorName ==
        "xyz.openbmc_project.Certs.Error.CertificateLimitReached")
    {
        BMCWEB_LOG_ERROR("Certificate limit reached: {}", reason);
        messages::createLimitReachedForResource(asyncResp->res);
        return true;
    }
    if (dbusErrorName == "xyz.openbmc_project.Common.Error.NotAllowed")
    {
        BMCWEB_LOG_ERROR("Certificate Already exists: {}", reason);
        messages::resourceAlreadyExists(asyncResp->res, "Certificate",
                                        "CertificateString",
                                        "<posted certificate>");
        return true;
    }
    return false;
}

} // namespace redfish::nvidia
