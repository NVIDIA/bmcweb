// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright NVIDIA Authors
#pragma once

#include "bmcweb_config.h"

#include "async_resp.hpp"
#include "error_messages.hpp"
#include "http/utility.hpp"
#include "logging.hpp"

#include <boost/url/format.hpp>
#include <boost/url/url.hpp>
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
    return std::nullopt;
}
} // namespace nvidia_certs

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
