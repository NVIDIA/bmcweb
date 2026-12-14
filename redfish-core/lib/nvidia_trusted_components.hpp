// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright NVIDIA Authors
#pragma once

#include "async_resp.hpp"
#include "certificate_service.hpp"
#include "dbus_utility.hpp"
#include "error_messages.hpp"
#include "generated/enums/resource.hpp"
#include "generated/enums/trusted_component.hpp"
#include "logging.hpp"
#include "utility.hpp"

#include <boost/url/format.hpp>
#include <boost/url/url.hpp>
#include <nlohmann/json.hpp>
#include <sdbusplus/message.hpp>

#include <algorithm>
#include <array>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace redfish::nvidia
{

const std::array<std::string_view, 1> tpmTrustedComponentInterfaces = {
    "xyz.openbmc_project.Inventory.Item.TrustedComponent"};

/**
 * @brief Reports the TPM state the host last reported
 *
 * A TPM the host disabled is Disabled. A TPM the host has not reported yet,
 * for example after a BMC factory reset, is not Present and is reported as
 * StandbyOffline until the host sends its SMBIOS table.
 * @param asyncResp Response object
 * @param service D-Bus service owning the TPM inventory object
 * @param path D-Bus path of the TPM inventory object
 */
inline void getTpmEnabledState(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& service, const std::string& path)
{
    dbus::utility::getProperty<bool>(
        service, path, "xyz.openbmc_project.Object.Enable", "Enabled",
        [asyncResp, service,
         path](const boost::system::error_code& ec, bool enabled) {
            if (ec)
            {
                BMCWEB_LOG_ERROR("DBUS response error for TPM Enabled: {}", ec);
                messages::internalError(asyncResp->res);
                return;
            }
            if (!enabled)
            {
                asyncResp->res.jsonValue["Status"]["State"] =
                    resource::State::Disabled;
                return;
            }
            dbus::utility::getProperty<bool>(
                service, path, "xyz.openbmc_project.Inventory.Item", "Present",
                [asyncResp](const boost::system::error_code& ec2,
                            bool present) {
                    if (ec2)
                    {
                        if (ec2.value() == EBADR)
                        {
                            BMCWEB_LOG_DEBUG("No TPM Inventory.Item: {}", ec2);
                            return;
                        }
                        BMCWEB_LOG_ERROR("TPM Present read failed: {}", ec2);
                        messages::internalError(asyncResp->res);
                        return;
                    }
                    if (!present)
                    {
                        asyncResp->res.jsonValue["Status"]["State"] =
                            resource::State::StandbyOffline;
                    }
                });
        });
}

/**
 * @brief Reads TrustedComponentType of a TPM from D-Bus
 * @param asyncResp Response object
 * @param service D-Bus service owning the TPM inventory object
 * @param path D-Bus path of the TPM inventory object
 */
inline void getTpmTrustedComponentType(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& service, const std::string& path)
{
    dbus::utility::getProperty<std::string>(
        service, path, std::string(tpmTrustedComponentInterfaces[0]),
        "TrustedComponentType",
        [asyncResp](const boost::system::error_code& ec,
                    const std::string& typeVal) {
            if (ec)
            {
                BMCWEB_LOG_ERROR("Error reading TrustedComponentType: {}", ec);
                messages::internalError(asyncResp->res);
                return;
            }
            if (typeVal ==
                "xyz.openbmc_project.Inventory.Item.TrustedComponent."
                "ComponentAttachType.Discrete")
            {
                asyncResp->res.jsonValue["TrustedComponentType"] =
                    trusted_component::TrustedComponentType::Discrete;
            }
            else if (typeVal ==
                     "xyz.openbmc_project.Inventory.Item.TrustedComponent."
                     "ComponentAttachType.Integrated")
            {
                asyncResp->res.jsonValue["TrustedComponentType"] =
                    trusted_component::TrustedComponentType::Integrated;
            }
        });
}

/**
 * @brief Adds the TPM properties that do not come from D-Bus
 */
inline void addTpmComponentProperties(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisID, const std::string& componentID)
{
    asyncResp->res.jsonValue["Status"]["State"] = resource::State::Enabled;
    asyncResp->res.jsonValue["Status"]["Health"] = resource::Health::OK;
    asyncResp->res.jsonValue["Certificates"]["@odata.id"] = boost::urls::format(
        "/redfish/v1/Chassis/{}/TrustedComponents/{}/Certificates", chassisID,
        componentID);
}

/**
 * @brief Adds the TPM properties read from one interface of the TPM object
 */
inline void getTpmInterfaceProperties(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& service, const std::string& path,
    const std::string& interface)
{
    if (interface == tpmTrustedComponentInterfaces[0])
    {
        getTpmTrustedComponentType(asyncResp, service, path);
    }
    else if (interface == "xyz.openbmc_project.Object.Enable")
    {
        getTpmEnabledState(asyncResp, service, path);
    }
}

constexpr const char* tpmCertManagerRoot = "/xyz/openbmc_project/certs/tpm";
constexpr const char* certCertificateIntf =
    "xyz.openbmc_project.Certs.Certificate";
constexpr const char* certInstallInterface =
    "xyz.openbmc_project.Certs.Install";
constexpr const char* objectDeleteIntf = "xyz.openbmc_project.Object.Delete";

/**
 * @brief Certificate ids published by phosphor-certificate-manager are
 * decimal numbers; anything else cannot name a TPM certificate.
 */
inline bool isCertificateId(std::string_view certificateID)
{
    return !certificateID.empty() &&
           std::ranges::all_of(certificateID, [](char c) {
               return c >= '0' && c <= '9';
           });
}

/**
 * @brief Runs callback if componentID is a TPM trusted component of the
 * chassis, otherwise responds 404
 */
inline void checkTpmTrustedComponent(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& componentID, const std::string& chassisPath,
    const std::function<void()>& callback)
{
    dbus::utility::getSubTreePaths(
        chassisPath, 0, tpmTrustedComponentInterfaces,
        [asyncResp, componentID,
         callback](const boost::system::error_code& ec,
                   const dbus::utility::MapperGetSubTreePathsResponse& paths) {
            if (!ec)
            {
                for (const std::string& path : paths)
                {
                    if (sdbusplus::message::object_path(path).filename() ==
                        componentID)
                    {
                        callback();
                        return;
                    }
                }
            }
            messages::resourceNotFound(asyncResp->res, "TrustedComponent",
                                       componentID);
        });
}

/**
 * @brief Reads whether the host reported a TPM enabled
 *
 * smbios-mdr keeps the certificate of a TPM the host disabled, so it can be
 * shown again as soon as the host reports the TPM enabled. It is hidden while
 * the TPM is disabled. A TPM without the Enable interface counts as enabled.
 * If the state cannot be read, the request fails with an internal error and
 * the callback is not called.
 * @param asyncResp Response object
 * @param componentID ID of the TPM
 * @param chassisPath D-Bus path of the chassis holding the TPM
 * @param callback Called with the enabled state
 */
inline void getTpmEnabled(const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
                          const std::string& componentID,
                          const std::string& chassisPath,
                          const std::function<void(bool)>& callback)
{
    dbus::utility::getSubTree(
        chassisPath, 0, tpmTrustedComponentInterfaces,
        [asyncResp, componentID,
         callback](const boost::system::error_code& ec,
                   const dbus::utility::MapperGetSubTreeResponse& subtree) {
            if (ec)
            {
                BMCWEB_LOG_ERROR("TPM lookup failed: {}", ec);
                messages::internalError(asyncResp->res);
                return;
            }
            for (const auto& [path, services] : subtree)
            {
                if (sdbusplus::message::object_path(path).filename() !=
                        componentID ||
                    services.empty())
                {
                    continue;
                }
                dbus::utility::getProperty<bool>(
                    services[0].first, path,
                    "xyz.openbmc_project.Object.Enable", "Enabled",
                    [asyncResp, callback](const boost::system::error_code& ec2,
                                          bool enabled) {
                        if (ec2.value() == EBADR)
                        {
                            callback(true);
                            return;
                        }
                        if (ec2)
                        {
                            BMCWEB_LOG_ERROR("TPM Enabled read failed: {}",
                                             ec2);
                            messages::internalError(asyncResp->res);
                            return;
                        }
                        callback(enabled);
                    });
                return;
            }
            callback(false);
        });
}

/**
 * @brief Lists the certificates of a TPM as collection members
 * @param asyncResp Response object
 * @param url URL of the certificate collection
 * @param componentID ID of the TPM
 */
inline void addTpmCertificateMembers(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const boost::urls::url& url, const std::string& componentID)
{
    constexpr std::array<std::string_view, 1> interfaces = {
        certCertificateIntf};
    dbus::utility::getSubTreePaths(
        std::string(tpmCertManagerRoot) + "/" + componentID, 0, interfaces,
        [asyncResp,
         url](const boost::system::error_code& ec,
              const dbus::utility::MapperGetSubTreePathsResponse& paths) {
            if (ec)
            {
                BMCWEB_LOG_DEBUG("No TPM certificate: {}", ec);
                return;
            }
            nlohmann::json& members = asyncResp->res.jsonValue["Members"];
            for (const std::string& path : paths)
            {
                boost::urls::url memberUrl = url;
                crow::utility::appendUrlPieces(
                    memberUrl,
                    sdbusplus::message::object_path(path).filename());
                members.push_back({{"@odata.id", memberUrl}});
            }
            asyncResp->res.jsonValue["Members@odata.count"] = members.size();
        });
}

/**
 * @brief GET of the certificate collection of a TPM
 */
inline void handleTpmCertificatesCollectionGet(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisID, const std::string& componentID,
    const std::string& chassisPath)
{
    checkTpmTrustedComponent(
        asyncResp, componentID, chassisPath,
        [asyncResp, chassisID, componentID, chassisPath] {
            const boost::urls::url url = boost::urls::format(
                "/redfish/v1/Chassis/{}/TrustedComponents/{}/Certificates",
                chassisID, componentID);
            asyncResp->res.jsonValue["@odata.id"] = url;
            asyncResp->res.jsonValue["@odata.type"] =
                "#CertificateCollection.CertificateCollection";
            asyncResp->res.jsonValue["Name"] = "TPM Certificate Collection";
            asyncResp->res.jsonValue["Members"] = nlohmann::json::array();
            asyncResp->res.jsonValue["Members@odata.count"] = 0;
            asyncResp->res.jsonValue["@Redfish.SupportedCertificates"] = {
                "PEM"};

            getTpmEnabled(asyncResp, componentID, chassisPath,
                          [asyncResp, url, componentID](bool enabled) {
                              if (enabled)
                              {
                                  addTpmCertificateMembers(asyncResp, url,
                                                           componentID);
                              }
                          });
        });
}

/**
 * @brief Fills the response for a TPM certificate
 *
 * The shared helper leaves out CertificateType, and leaves Issuer or Subject
 * as null when the certificate has none. The host firmware reads
 * CertificateType to know the encoding, and an endorsement key certificate
 * has an empty Subject by the TCG profile, so both are set here first.
 */
inline void getTpmCertificateProperties(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& objectPath, const std::string& service,
    const std::string& certId, const boost::urls::url& certURL,
    const std::string& componentID)
{
    asyncResp->res.jsonValue["CertificateType"] = "PEM";
    asyncResp->res.jsonValue["Issuer"] = nlohmann::json::object();
    asyncResp->res.jsonValue["Subject"] = nlohmann::json::object();
    getCertificateProperties(asyncResp, objectPath, service, certId, certURL,
                             componentID + " Endorsement Key Certificate");
}

/**
 * @brief Fills the response for a TPM certificate by ID
 */
inline void getTpmCertificate(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisID, const std::string& componentID,
    const std::string& certificateID)
{
    const std::string certPath = std::string(tpmCertManagerRoot) + "/" +
                                 componentID + "/" + certificateID;
    constexpr std::array<std::string_view, 1> interfaces = {
        certCertificateIntf};
    dbus::utility::getDbusObject(
        certPath, interfaces,
        [asyncResp, chassisID, componentID, certificateID,
         certPath](const boost::system::error_code& ec,
                   const dbus::utility::MapperGetObject& object) {
            if (ec == boost::system::errc::io_error || (!ec && object.empty()))
            {
                messages::resourceNotFound(asyncResp->res, "Certificate",
                                           certificateID);
                return;
            }
            if (ec)
            {
                BMCWEB_LOG_ERROR("TPM certificate lookup failed: {}", ec);
                messages::internalError(asyncResp->res);
                return;
            }
            const boost::urls::url certURL = boost::urls::format(
                "/redfish/v1/Chassis/{}/TrustedComponents/{}/Certificates/{}",
                chassisID, componentID, certificateID);
            getTpmCertificateProperties(asyncResp, certPath,
                                        object.begin()->first, certificateID,
                                        certURL, componentID);
        });
}

/**
 * @brief GET of a TPM certificate
 */
inline void handleTpmCertificateGet(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisID, const std::string& componentID,
    const std::string& certificateID, const std::string& chassisPath)
{
    checkTpmTrustedComponent(
        asyncResp, componentID, chassisPath,
        [asyncResp, chassisID, componentID, certificateID, chassisPath] {
            if (!isCertificateId(certificateID))
            {
                messages::resourceNotFound(asyncResp->res, "Certificate",
                                           certificateID);
                return;
            }
            getTpmEnabled(asyncResp, componentID, chassisPath,
                          [asyncResp, chassisID, componentID,
                           certificateID](bool enabled) {
                              if (!enabled)
                              {
                                  messages::resourceNotFound(asyncResp->res,
                                                             "Certificate",
                                                             certificateID);
                                  return;
                              }
                              getTpmCertificate(asyncResp, chassisID,
                                                componentID, certificateID);
                          });
        });
}

/**
 * @brief Installs a TPM certificate through the certificate manager
 *
 * The install is synchronous: the response is the installed certificate.
 * The certificate manager holds one certificate per TPM and refuses a second
 * install; that is reported as a conflict, and replacing the certificate is a
 * DELETE followed by a POST.
 */
inline void installTpmCertificate(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisID, const std::string& componentID,
    const std::string& certificate)
{
    const std::string managerPath =
        std::string(tpmCertManagerRoot) + "/" + componentID;
    constexpr std::array<std::string_view, 1> interfaces = {
        certInstallInterface};
    dbus::utility::getDbusObject(
        managerPath, interfaces,
        [asyncResp, chassisID, componentID, certificate,
         managerPath](const boost::system::error_code& ec,
                      const dbus::utility::MapperGetObject& object) {
            if (ec || object.empty())
            {
                BMCWEB_LOG_ERROR("No certificate manager at {}: {}",
                                 managerPath, ec);
                messages::internalError(asyncResp->res);
                return;
            }
            const std::string service = object.begin()->first;
            std::shared_ptr<CertificateFile> certFile =
                std::make_shared<CertificateFile>(certificate);
            dbus::utility::async_method_call(
                asyncResp,
                [asyncResp, chassisID, componentID, certFile, service](
                    const boost::system::error_code& ec2,
                    sdbusplus::message_t& msg, const std::string& objectPath) {
                    if (ec2)
                    {
                        const sd_bus_error* dbusError = msg.get_error();
                        const std::string_view name =
                            (dbusError != nullptr && dbusError->name != nullptr)
                                ? dbusError->name
                                : "";
                        if (name == "xyz.openbmc_project.Certs.Error."
                                    "CertificateLimitReached")
                        {
                            messages::resourceAlreadyExists(
                                asyncResp->res, "Certificate",
                                "TrustedComponent", componentID);
                            return;
                        }
                        if (name ==
                            "xyz.openbmc_project.Certs.Error.InvalidCertificate")
                        {
                            messages::propertyValueError(asyncResp->res,
                                                         "CertificateString");
                            return;
                        }
                        BMCWEB_LOG_ERROR("TPM certificate install failed: {}",
                                         ec2);
                        messages::internalError(asyncResp->res);
                        return;
                    }
                    const std::string certID =
                        sdbusplus::message::object_path(objectPath).filename();
                    const boost::urls::url certURL = boost::urls::format(
                        "/redfish/v1/Chassis/{}/TrustedComponents/{}/Certificates/{}",
                        chassisID, componentID, certID);
                    asyncResp->res.result(boost::beast::http::status::created);
                    getTpmCertificateProperties(asyncResp, objectPath, service,
                                                certID, certURL, componentID);
                },
                service, managerPath, certInstallInterface, "Install",
                certFile->getCertFilePath());
        });
}

/**
 * @brief Installs a certificate POSTed to the collection of a TPM
 */
inline void handleTpmCertificatePost(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisID, const std::string& componentID,
    const std::string& certificate, const std::string& chassisPath)
{
    checkTpmTrustedComponent(asyncResp, componentID, chassisPath,
                             [asyncResp, chassisID, componentID, certificate] {
                                 installTpmCertificate(asyncResp, chassisID,
                                                       componentID,
                                                       certificate);
                             });
}

/**
 * @brief Deletes a TPM certificate
 */
inline void handleTpmCertificateDelete(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& componentID, const std::string& certificateID,
    const std::string& chassisPath)
{
    checkTpmTrustedComponent(
        asyncResp, componentID, chassisPath,
        [asyncResp, componentID, certificateID] {
            if (!isCertificateId(certificateID))
            {
                messages::resourceNotFound(asyncResp->res, "Certificate",
                                           certificateID);
                return;
            }
            const std::string certPath = std::string(tpmCertManagerRoot) + "/" +
                                         componentID + "/" + certificateID;
            constexpr std::array<std::string_view, 1> interfaces = {
                objectDeleteIntf};
            dbus::utility::getDbusObject(
                certPath, interfaces,
                [asyncResp, certificateID,
                 certPath](const boost::system::error_code& ec,
                           const dbus::utility::MapperGetObject& object) {
                    if (ec == boost::system::errc::io_error ||
                        (!ec && object.empty()))
                    {
                        messages::resourceNotFound(
                            asyncResp->res, "Certificate", certificateID);
                        return;
                    }
                    if (ec)
                    {
                        BMCWEB_LOG_ERROR("TPM certificate lookup failed: {}",
                                         ec);
                        messages::internalError(asyncResp->res);
                        return;
                    }
                    deleteCertificate(
                        asyncResp, object.begin()->first,
                        sdbusplus::message::object_path(certPath));
                });
        });
}

} // namespace redfish::nvidia
