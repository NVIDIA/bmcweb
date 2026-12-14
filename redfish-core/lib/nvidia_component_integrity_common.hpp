// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright NVIDIA Authors
#pragma once

// ComponentIntegrity handlers for objects under
// /xyz/openbmc_project/component_integrity that implement
// xyz.openbmc_project.Attestation.ComponentIntegrity. Based on the upstream
// change https://gerrit.openbmc.org/c/openbmc/bmcweb/+/88828. The downstream
// SPDM code in component_integrity.hpp runs first and hands over here for
// Ids that are not SPDM responders.

#include "async_resp.hpp"
#include "dbus_utility.hpp"
#include "error_messages.hpp"
#include "generated/enums/component_integrity.hpp"
#include "logging.hpp"
#include "nvidia_component_integrity.hpp"
#include "utils/chassis_utils.hpp"
#include "utils/collection.hpp"
#include "utils/dbus_utils.hpp"
#include "utils/time_utils.hpp"

#include <boost/url/format.hpp>
#include <nlohmann/json.hpp>
#include <sdbusplus/message.hpp>
#include <sdbusplus/unpack_properties.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace redfish::nvidia
{

constexpr std::array<std::string_view, 1> commonComponentIntegrityInterfaces = {
    "xyz.openbmc_project.Attestation.ComponentIntegrity"};

inline component_integrity::ComponentIntegrityType dbusTypeToRedfishType(
    const std::string& dbusType)
{
    if (dbusType ==
        "xyz.openbmc_project.Attestation.ComponentIntegrity.SecurityTechnologyType.SPDM")
    {
        return component_integrity::ComponentIntegrityType::SPDM;
    }
    if (dbusType ==
        "xyz.openbmc_project.Attestation.ComponentIntegrity.SecurityTechnologyType.TPM")
    {
        return component_integrity::ComponentIntegrityType::TPM;
    }
    if (dbusType ==
        "xyz.openbmc_project.Attestation.ComponentIntegrity.SecurityTechnologyType.OEM")
    {
        return component_integrity::ComponentIntegrityType::OEM;
    }
    return component_integrity::ComponentIntegrityType::Invalid;
}

constexpr const char* identityAuthenticationIntf =
    "xyz.openbmc_project.Attestation.IdentityAuthentication";

// From 88828.
inline component_integrity::VerificationStatus dbusVerificationStatusToRedfish(
    const std::string& dbusStatus)
{
    if (dbusStatus ==
        "xyz.openbmc_project.Attestation.IdentityAuthentication.VerificationStatus.Success")
    {
        return component_integrity::VerificationStatus::Success;
    }
    if (dbusStatus ==
        "xyz.openbmc_project.Attestation.IdentityAuthentication.VerificationStatus.Failed")
    {
        return component_integrity::VerificationStatus::Failed;
    }
    return component_integrity::VerificationStatus::Invalid;
}

// From 88828 (fillIdentityAuthenticationProperties), with the JSON location
// passed in.
inline void afterGetIdentityAuthentication(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const nlohmann::json::json_pointer& jsonPtr,
    const boost::system::error_code& ec,
    const dbus::utility::DBusPropertiesMap& properties)
{
    if (ec)
    {
        if (ec.value() == EBADR)
        {
            return;
        }
        BMCWEB_LOG_ERROR("DBUS response error for IdentityAuthentication: {}",
                         ec);
        messages::internalError(asyncResp->res);
        return;
    }
    const std::string* responderStatus = nullptr;
    if (!sdbusplus::unpackPropertiesNoThrow(
            dbus_utils::UnpackErrorPrinter(), properties,
            "ResponderVerificationStatus", responderStatus))
    {
        messages::internalError(asyncResp->res);
        return;
    }
    if (responderStatus == nullptr)
    {
        return;
    }
    // Unknown has no Redfish value: VerificationStatus is left out.
    component_integrity::VerificationStatus rfStatus =
        dbusVerificationStatusToRedfish(*responderStatus);
    if (rfStatus != component_integrity::VerificationStatus::Invalid)
    {
        asyncResp->res.jsonValue[jsonPtr]["VerificationStatus"] = rfStatus;
    }
}

inline void afterGetResponderIdentity(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const nlohmann::json::json_pointer& jsonPtr, const std::string& chassisId,
    const std::string& componentId, const boost::system::error_code& ec,
    const dbus::utility::MapperEndPoints& certPaths)
{
    if (ec || certPaths.empty())
    {
        BMCWEB_LOG_DEBUG("No responder_identified_by association: {}", ec);
        return;
    }
    asyncResp->res.jsonValue[jsonPtr]["ComponentCertificate"]["@odata.id"] =
        boost::urls::format(
            "/redfish/v1/Chassis/{}/TrustedComponents/{}/Certificates/{}",
            chassisId, componentId,
            sdbusplus::message::object_path(certPaths.front()).filename());
}

/**
 * @brief Fill ComponentCertificate and VerificationStatus. The D-Bus side is
 * the same for TPM and SPDM; only the place in the JSON differs.
 * @param chassisId - chassis of the TrustedComponent
 * @param componentId - the TrustedComponent
 * @param jsonPtr - where to add them, e.g. /TPM/IdentityAuthentication
 */
inline void addIdentityAuthentication(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& service, const std::string& path,
    const std::string& chassisId, const std::string& componentId,
    const nlohmann::json::json_pointer& jsonPtr)
{
    dbus::utility::getAssociationEndPoints(
        path + "/responder_identified_by",
        std::bind_front(afterGetResponderIdentity, asyncResp, jsonPtr,
                        chassisId, componentId));
    dbus::utility::getAllProperties(
        service, path, identityAuthenticationIntf,
        std::bind_front(afterGetIdentityAuthentication, asyncResp, jsonPtr));
}

// The reporting association names the TrustedComponent that
// TargetComponentURI, a required property, points to. Objects without it
// cannot be described yet: they are left out of the collection and their GET
// answers 404.
constexpr std::string_view reportingAssociation = "reporting";
constexpr std::array<std::string_view, 1> associationInterfaces = {
    "xyz.openbmc_project.Association"};

inline void addReportedComponentIntegrityMembers(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const dbus::utility::MapperGetSubTreePathsResponse& paths,
    const boost::system::error_code& ec,
    const dbus::utility::MapperGetSubTreePathsResponse& associationPaths)
{
    if (ec)
    {
        BMCWEB_LOG_DEBUG("No ComponentIntegrity associations: {}", ec);
        return;
    }
    nlohmann::json::array_t& members =
        collection_util::getJsonArray(asyncResp->res.jsonValue, "Members");
    for (const std::string& path : paths)
    {
        const std::string reporting =
            path + "/" + std::string(reportingAssociation);
        if (std::ranges::find(associationPaths, reporting) ==
            associationPaths.end())
        {
            BMCWEB_LOG_DEBUG("{} has no reporting association", path);
            continue;
        }
        nlohmann::json::object_t member;
        member["@odata.id"] = boost::urls::format(
            "/redfish/v1/ComponentIntegrity/{}",
            sdbusplus::message::object_path(path).filename());
        members.emplace_back(std::move(member));
    }
    asyncResp->res.jsonValue["Members@odata.count"] = members.size();
}

inline void afterGetComponentIntegrityPaths(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const boost::system::error_code& ec,
    const dbus::utility::MapperGetSubTreePathsResponse& paths)
{
    if (ec || paths.empty())
    {
        BMCWEB_LOG_DEBUG("No ComponentIntegrity objects: {}", ec);
        return;
    }
    dbus::utility::getSubTreePaths(
        componentIntegrityRootPath, 0, associationInterfaces,
        std::bind_front(addReportedComponentIntegrityMembers, asyncResp,
                        paths));
}

/**
 * @brief Add the ComponentIntegrity objects to the collection. The SPDM
 * responders are added by the downstream SPDM code.
 */
inline void appendCommonComponentIntegrityMembers(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp)
{
    dbus::utility::getSubTreePaths(
        componentIntegrityRootPath, 0, commonComponentIntegrityInterfaces,
        std::bind_front(afterGetComponentIntegrityPaths, asyncResp));
}

inline void addComponentProtectedLink(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& endpoint, const bool& status, const std::string& url)
{
    if (!status)
    {
        BMCWEB_LOG_DEBUG("No Redfish URL for {}", endpoint);
        return;
    }
    nlohmann::json::object_t link;
    link["@odata.id"] = url;
    asyncResp->res.jsonValue["Links"]["ComponentsProtected"].push_back(
        std::move(link));
}

// Links.ComponentsProtected from every endpoint of the authenticating
// association: a root of trust may protect more than one component.
inline void afterGetAuthenticating(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const boost::system::error_code& ec,
    const dbus::utility::MapperEndPoints& endpoints)
{
    if (ec)
    {
        BMCWEB_LOG_DEBUG("No authenticating association: {}", ec);
        return;
    }
    for (const std::string& endpoint : endpoints)
    {
        chassis_utils::getRedfishURL(
            endpoint,
            std::bind_front(addComponentProtectedLink, asyncResp, endpoint));
    }
}

// From 88828 (fillComponentIntegrityProperties), then the per Type block.
inline void afterGetCommonComponentIntegrityProperties(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& service, const std::string& path,
    const std::string& chassisId, const std::string& componentId,
    const boost::system::error_code& ec,
    const dbus::utility::DBusPropertiesMap& properties)
{
    if (ec)
    {
        BMCWEB_LOG_ERROR("DBUS response error for ComponentIntegrity: {}", ec);
        messages::internalError(asyncResp->res);
        return;
    }

    const bool* enabled = nullptr;
    const std::string* type = nullptr;
    const std::string* typeVersion = nullptr;
    const uint64_t* lastUpdated = nullptr;
    if (!sdbusplus::unpackPropertiesNoThrow(
            dbus_utils::UnpackErrorPrinter(), properties, "Enabled", enabled,
            "Type", type, "TypeVersion", typeVersion, "LastUpdated",
            lastUpdated))
    {
        messages::internalError(asyncResp->res);
        return;
    }

    if (enabled != nullptr)
    {
        asyncResp->res.jsonValue["ComponentIntegrityEnabled"] = *enabled;
    }
    component_integrity::ComponentIntegrityType rfType =
        component_integrity::ComponentIntegrityType::Invalid;
    if (type != nullptr)
    {
        rfType = dbusTypeToRedfishType(*type);
        if (rfType != component_integrity::ComponentIntegrityType::Invalid)
        {
            asyncResp->res.jsonValue["ComponentIntegrityType"] = rfType;
        }
    }
    if (typeVersion != nullptr)
    {
        // The schema requires an empty string when security protocols are
        // disabled.
        if (enabled != nullptr && !*enabled)
        {
            asyncResp->res.jsonValue["ComponentIntegrityTypeVersion"] = "";
        }
        else
        {
            asyncResp->res.jsonValue["ComponentIntegrityTypeVersion"] =
                *typeVersion;
        }
    }
    if (lastUpdated != nullptr && *lastUpdated != 0)
    {
        asyncResp->res.jsonValue["LastUpdated"] =
            redfish::time_utils::getDateTimeUintMs(*lastUpdated);
    }

    // The schema leaves the TPM and SPDM properties out when
    // ComponentIntegrityEnabled is false.
    if (enabled != nullptr && !*enabled)
    {
        return;
    }
    if (rfType == component_integrity::ComponentIntegrityType::TPM)
    {
        getTpmProvisionedData(asyncResp, service, path);
        addIdentityAuthentication(asyncResp, service, path, chassisId,
                                  componentId,
                                  "/TPM/IdentityAuthentication"_json_pointer);
    }
    else if (rfType == component_integrity::ComponentIntegrityType::SPDM)
    {
        addIdentityAuthentication(
            asyncResp, service, path, chassisId, componentId,
            "/SPDM/IdentityAuthentication/ResponderAuthentication"_json_pointer);
    }
}

/**
 * @brief Fill the resource once the TrustedComponent and its chassis are
 * known. The same for every Type: reporting gives TargetComponentURI,
 * authenticating gives Links.ComponentsProtected. Only the TPM or SPDM block
 * depends on the Type.
 */
inline void afterGetTrustedComponentChassis(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp, const std::string& id,
    const std::string& service, const std::string& path,
    const std::string& trustedComponent, const boost::system::error_code& ec,
    const dbus::utility::MapperEndPoints& chassis)
{
    if (ec || chassis.empty())
    {
        BMCWEB_LOG_ERROR("{} has no contained_by association: {}",
                         trustedComponent, ec);
        messages::internalError(asyncResp->res);
        return;
    }
    const std::string chassisId =
        sdbusplus::message::object_path(chassis.front()).filename();
    const std::string componentId =
        sdbusplus::message::object_path(trustedComponent).filename();

    asyncResp->res.jsonValue["@odata.type"] =
        "#ComponentIntegrity.v1_4_0.ComponentIntegrity";
    asyncResp->res.jsonValue["@odata.id"] =
        boost::urls::format("/redfish/v1/ComponentIntegrity/{}", id);
    asyncResp->res.jsonValue["Id"] = id;
    asyncResp->res.jsonValue["Name"] = "Component Integrity";
    asyncResp->res.jsonValue["TargetComponentURI"] = boost::urls::format(
        "/redfish/v1/Chassis/{}/TrustedComponents/{}", chassisId, componentId);
    asyncResp->res.jsonValue["Links"]["ComponentsProtected"] =
        nlohmann::json::array();

    dbus::utility::getAssociationEndPoints(
        path + "/authenticating",
        std::bind_front(afterGetAuthenticating, asyncResp));
    dbus::utility::getAllProperties(
        service, path, "xyz.openbmc_project.Attestation.ComponentIntegrity",
        std::bind_front(afterGetCommonComponentIntegrityProperties, asyncResp,
                        service, path, chassisId, componentId));
}

inline void afterGetReporting(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp, const std::string& id,
    const std::string& service, const std::string& path,
    const boost::system::error_code& ec,
    const dbus::utility::MapperEndPoints& endpoints)
{
    if (ec && ec.value() != EBADR)
    {
        BMCWEB_LOG_ERROR("Reporting association lookup failed for {}: {}", path,
                         ec);
        messages::internalError(asyncResp->res);
        return;
    }
    if (ec || endpoints.empty())
    {
        BMCWEB_LOG_DEBUG("{} has no reporting association", path);
        messages::resourceNotFound(asyncResp->res, "ComponentIntegrity", id);
        return;
    }
    const std::string& trustedComponent = endpoints.front();
    dbus::utility::getAssociationEndPoints(
        trustedComponent + "/contained_by",
        std::bind_front(afterGetTrustedComponentChassis, asyncResp, id, service,
                        path, trustedComponent));
}

inline void afterGetCommonComponentIntegritySubTree(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp, const std::string& id,
    const boost::system::error_code& ec,
    const dbus::utility::MapperGetSubTreeResponse& subtree)
{
    if (isObjectMapperNotFound(ec))
    {
        messages::resourceNotFound(asyncResp->res, "ComponentIntegrity", id);
        return;
    }
    if (ec)
    {
        BMCWEB_LOG_ERROR("DBUS response error {}", ec);
        messages::internalError(asyncResp->res);
        return;
    }
    for (const auto& [path, serviceMap] : subtree)
    {
        if (sdbusplus::message::object_path(path).filename() != id ||
            serviceMap.empty())
        {
            continue;
        }
        dbus::utility::getAssociationEndPoints(
            path + "/" + std::string(reportingAssociation),
            std::bind_front(afterGetReporting, asyncResp, id,
                            serviceMap.front().first, path));
        return;
    }
    messages::resourceNotFound(asyncResp->res, "ComponentIntegrity", id);
}

/**
 * @brief GET of a ComponentIntegrity object that is not an SPDM responder.
 * Called by the downstream SPDM GET when the Id is not an SPDM responder.
 */
inline void handleCommonComponentIntegrityGet(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp, const std::string& id)
{
    dbus::utility::getSubTreeReportNotFound(
        componentIntegrityRootPath, 0, commonComponentIntegrityInterfaces,
        std::bind_front(afterGetCommonComponentIntegritySubTree, asyncResp,
                        id));
}

} // namespace redfish::nvidia
