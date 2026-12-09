/*
 * SPDX-FileCopyrightText: Copyright (c) 2021-2024 NVIDIA CORPORATION &
 * AFFILIATES. All rights reserved. SPDX-License-Identifier: Apache-2.0
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 * http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#pragma once

#include <app.hpp>
#include <dbus_utility.hpp>
#include <error_messages.hpp>
#include <nvidia_component_integrity_common.hpp>
#include <openbmc_dbus_rest.hpp>
#include <ossl_random.hpp>
#include <registries/privilege_registry.hpp>
#include <sdbusplus/asio/property.hpp>
#include <task.hpp>
#include <utils/certificate_utils.hpp>
#include <utils/chassis_utils.hpp>
#include <utils/collection.hpp>
#include <utils/dbus_utils.hpp>
#include <utils/json_utils.hpp>
#include <utils/nvidia_device_prefix.hpp>
#include <utils/nvidia_stl_utils.hpp>
#include <utils/nvidia_time_utils.hpp>
#include <utils/stl_utils.hpp>
#include <utils/time_utils.hpp>

namespace redfish
{

constexpr const char* rootSPDMDbusPath = "/xyz/openbmc_project/SPDM";
constexpr const char* spdmResponderIntf = "xyz.openbmc_project.SPDM.Responder";
constexpr const char* spdmInventoryIntf =
    "xyz.openbmc_project.inventory.Item.SPDMResponder";
constexpr const char* spdmBusName = "xyz.openbmc_project.SPDM";

constexpr uint32_t spdmCertCapability = (1U << 1);

using GetObjectType =
    std::vector<std::pair<std::string, std::vector<std::string>>>;
using SPDMCertificates = std::vector<std::tuple<uint8_t, std::string>>;
using SignedMeasurementData = std::vector<uint8_t>;

struct SPDMMeasurementData
{
    uint8_t slot{};
    SPDMCertificates certs;
    std::string hashAlgo;
    std::string signAlgo;
    uint8_t version{};
    std::string measurement;
    std::vector<uint8_t> nonce;
};

/**
 * @brief Generates a random 32-byte nonce for SPDM Refresh
 * @return The nonce, or std::nullopt if random generation failed
 */
inline std::optional<std::vector<uint8_t>> generateSpdmNonce()
{
    bmcweb::OpenSSLGenerator gen;
    std::vector<uint8_t> nonce(32);
    for (uint8_t& byte : nonce)
    {
        byte = gen();
        if (gen.error())
        {
            return std::nullopt;
        }
    }
    return nonce;
}

/**
 * @brief Checks whether spdmd's published Nonce is the one sent in Refresh
 * @param sent The nonce sent in the Refresh call
 * @param published The Nonce property published by spdmd with the result
 * @return true if sent is a 32-byte nonce and equals published
 */
inline bool spdmNonceMatches(const std::vector<uint8_t>& sent,
                             const std::vector<uint8_t>& published)
{
    return sent.size() == 32 && published == sent;
}

/**
 * @brief Checks whether spdmd rejected Refresh because the responder is busy
 * @param msg The D-Bus reply message of the Refresh call
 * @return true if the reply is the Common.Error.Unavailable error
 */
inline bool isSpdmResponderBusy(const sdbusplus::message_t& msg)
{
    const sd_bus_error* dbusError = msg.get_error();
    return dbusError != nullptr && dbusError->name != nullptr &&
           std::string_view(dbusError->name) ==
               "xyz.openbmc_project.Common.Error.Unavailable";
}

// Measurements for index 11 and 12 take around 17 seconds each,
// for other indices it is around 1 second.
// In a worst case scenario measurements for 254 indices will take
// 286 seconds - rounded up to 300 seconds.
static const int spdmMeasurementTimeout = 300;
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables)
static std::map<std::string, SPDMMeasurementData> spdmMeasurementData;

inline std::string getVersionStr(const uint8_t version)
{
    switch (version)
    {
        case 0x11:
            return "1.1.0";
        case 0x10:
            return "1.0.0";
        case 0x12:
            return "1.2.0";
        default:
            return "unknown";
    }
}

inline std::string stripPrefix(const std::string& str,
                               const std::string& prefix)
{
    if (str.starts_with(prefix))
    {
        return str.substr(prefix.size());
    }
    return str;
}
inline bool startsWithPrefix(const std::string& str, const std::string& prefix)
{
    return str.starts_with(prefix);
}

inline SPDMMeasurementData parseSPDMInterfaceProperties(
    const dbus::utility::DBusPropertiesMap& propMap)
{
    SPDMMeasurementData config{};
    for (const auto& property : propMap)
    {
        if (property.first == "Version")
        {
            const uint8_t* version = std::get_if<uint8_t>(&property.second);

            if (version == nullptr)
            {
                continue;
            }
            config.version = *version;
        }
        else if (property.first == "Slot")
        {
            const uint8_t* slot = std::get_if<uint8_t>(&property.second);
            if (slot == nullptr)
            {
                continue;
            }
            config.slot = *slot;
        }
        else if (property.first == "HashingAlgorithm")
        {
            const std::string* hashAlgo =
                std::get_if<std::string>(&property.second);
            if (hashAlgo == nullptr)
            {
                continue;
            }
            config.hashAlgo = stripPrefix(
                *hashAlgo,
                "xyz.openbmc_project.SPDM.Responder.HashingAlgorithms.");
        }
        else if (property.first == "SigningAlgorithm")
        {
            const std::string* signAlgo =
                std::get_if<std::string>(&property.second);
            if (signAlgo == nullptr)
            {
                continue;
            }
            config.signAlgo = stripPrefix(
                *signAlgo,
                "xyz.openbmc_project.SPDM.Responder.SigningAlgorithms.");
        }
        else if (property.first == "Certificate")
        {
            const SPDMCertificates* certs =
                std::get_if<SPDMCertificates>(&property.second);
            if (certs == nullptr)
            {
                continue;
            }
            config.certs = *certs;
        }
        else if (property.first == "SignedMeasurements")
        {
            const SignedMeasurementData* data =
                std::get_if<SignedMeasurementData>(&property.second);
            if (data == nullptr)
            {
                continue;
            }

            config.measurement.resize(data->size());
            std::ranges::copy(*data, config.measurement.begin());
            config.measurement =
                crow::utility::base64encode(config.measurement);
        }
        else if (property.first == "Nonce")
        {
            const auto* nonce =
                std::get_if<std::vector<uint8_t>>(&property.second);
            if (nonce == nullptr)
            {
                continue;
            }
            config.nonce = *nonce;
        }
    }
    return config;
}

/**
 * Function that retrieves all properties for SPDM Measurement object
 */
template <typename CallbackFunc>
inline void asyncGetSPDMMeasurementData(const std::string& objectPath,
                                        CallbackFunc&& callback)
{
    constexpr std::array<std::string_view, 1> interfaces = {spdmResponderIntf};
    dbus::utility::getSubTree(
        rootSPDMDbusPath, 0, interfaces,
        [objectPath, callback = std::forward<CallbackFunc>(callback)](
            const boost::system::error_code& mapperEc,
            const dbus::utility::MapperGetSubTreeResponse& subtree) mutable {
            if (mapperEc)
            {
                BMCWEB_LOG_ERROR("Unable to query SPDM responders: {}",
                                 mapperEc);
                SPDMMeasurementData config{};
                callback(std::move(config), mapperEc);
                return;
            }

            auto responder =
                std::ranges::find_if(subtree, [&objectPath](const auto& entry) {
                    return entry.first == objectPath;
                });
            if (responder == subtree.end() || responder->second.empty())
            {
                BMCWEB_LOG_DEBUG("SPDM responder not found: {}", objectPath);
                SPDMMeasurementData config{};
                callback(std::move(config),
                         boost::system::errc::make_error_code(
                             boost::system::errc::no_such_file_or_directory));
                return;
            }

            dbus::utility::getAllProperties(
                responder->second.front().first, objectPath, spdmResponderIntf,
                [objectPath, callback = std::move(callback)](
                    const boost::system::error_code& ec,
                    const dbus::utility::DBusPropertiesMap& resp) mutable {
                    SPDMMeasurementData config{};
                    if (ec)
                    {
                        BMCWEB_LOG_ERROR(
                            "Failed to get SPDM responder properties for {}: {}",
                            objectPath, ec);
                        callback(std::move(config), ec);
                        return;
                    }
                    config = parseSPDMInterfaceProperties(resp);
                    callback(std::move(config), ec);
                });
        });
}

/**
 * @brief Gets the certificate URI for a component
 * @param asyncResp The async response object
 * @param chassisURI The chassis URI to use as base
 * @param endpoint The endpoint path to extract component ID from
 */
inline void getCertificateURI(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const boost::urls::url& chassisURI, const std::string& endpoint)
{
    const std::string& inventoryEndpoint = endpoint + "/inventory_chassis";

    chassis_utils::getAssociationEndpoint(inventoryEndpoint, [asyncResp,
                                                              chassisURI,
                                                              inventoryEndpoint](
                                                                 const bool&
                                                                     status,
                                                                 const std::
                                                                     string&
                                                                         ep) {
        if (!status)
        {
            BMCWEB_LOG_DEBUG("Unable to get the association endpoint for ",
                             inventoryEndpoint);
            return;
        }

        try
        {
            sdbusplus::object_path endpointPath(ep);
            std::string endpointName = endpointPath.filename();
            std::string chassisName = chassisURI.segments().back();
            std::string componentID(device_prefix::strip(chassisName));

            std::string certificateURI = std::string(
                boost::urls::format(
                    "/redfish/v1/Chassis/{}/TrustedComponents/{}/Certificates/CertChain",
                    endpointName, componentID)
                    .encoded_path());

            asyncResp->res.jsonValue["SPDM"]["IdentityAuthentication"] = {
                {"ResponderAuthentication",
                 {{"ComponentCertificate", {{"@odata.id", certificateURI}}}}}};
        }
        catch (const std::exception& e)
        {
            BMCWEB_LOG_ERROR(
                "Failed to construct component certificate URI: {}", e.what());
        }
    });
}

/**
 * @brief Appends one protected component to Links.ComponentsProtected
 * @param asyncResp The async response object
 * @param endpoint Inventory path of the protected component (for logging)
 * @param status Whether the Redfish URL lookup succeeded
 * @param url Redfish URL of the protected component
 */
inline void addProtectedComponent(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& endpoint, const bool& status, const std::string& url)
{
    if (!status)
    {
        BMCWEB_LOG_DEBUG("Unable to get the Redfish URL for {}", endpoint);
        return;
    }
    nlohmann::json::object_t entry{};
    entry["@odata.id"] = url;
    asyncResp->res.jsonValue["Links"]["ComponentsProtected"].push_back(
        std::move(entry));
}

/**
 * @brief Populates Links.ComponentsProtected from the IRoT "inventory"
 *        association; an IRoT may protect several components
 *        (e.g. a chassis and its CPLD).
 * @param asyncResp The async response object
 * @param objPath Association object path that was queried
 * @param status Whether the association lookup succeeded
 * @param endpoints Inventory paths of the protected components
 */
inline void handleProtectedEndpoints(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& objPath, const bool& status,
    const std::vector<std::string>& endpoints)
{
    if (!status)
    {
        BMCWEB_LOG_DEBUG("Unable to get the association endpoints for {}",
                         objPath);
        return;
    }
    asyncResp->res.jsonValue["Links"]["ComponentsProtected"] =
        nlohmann::json::array();
    for (const std::string& ep : endpoints)
    {
        chassis_utils::getRedfishURL(
            ep, std::bind_front(addProtectedComponent, asyncResp, ep));
    }
}

/**
 * @brief Populates taskResponse for a completed SPDMGetSignedMeasurements
 *        task per DSP0266 sect. 12.2
 * @param taskData The measurement task
 * @param dataUri The URI of the action's data resource
 * @param config The measurement result of this task
 */
inline void setSpdmMeasurementTaskResponse(
    const std::shared_ptr<task::TaskData>& taskData, std::string dataUri,
    const SPDMMeasurementData& config)
{
    taskData->taskResponse.emplace<task::TaskResponseCallback>(
        [dataUri = std::move(dataUri), measurement = config.measurement,
         version = config.version, hashAlgo = config.hashAlgo,
         signAlgo = config.signAlgo](
            const std::shared_ptr<bmcweb::AsyncResp>& aResp) {
            aResp->res.addHeader(boost::beast::http::field::location, dataUri);
            aResp->res.jsonValue["@odata.type"] =
                "#ComponentIntegrity.v1_0_0."
                "SPDMGetSignedMeasurementsResponse";
            aResp->res.jsonValue["SignedMeasurements"] = measurement;
            aResp->res.jsonValue["Version"] = getVersionStr(version);
            aResp->res.jsonValue["HashingAlgorithm"] = hashAlgo;
            aResp->res.jsonValue["SigningAlgorithm"] = signAlgo;
        });
}

/**
 * @brief Gets the last nonce-matched result per responder, returned by /data
 * @return Map of SPDM responder object path to its result
 */
inline std::map<std::string, SPDMMeasurementData>&
    lastVerifiedSpdmMeasurements()
{
    static std::map<std::string, SPDMMeasurementData> results;
    return results;
}

/**
 * @brief Finishes the task as the task framework does on task::completed
 * @param taskData The measurement task to finish
 * @param objPath The SPDM responder object path of the task
 */
inline void finishSpdmMeasurementTask(
    const std::shared_ptr<task::TaskData>& taskData, const std::string& objPath)
{
    taskData->timer.cancel();
    taskData->finishTask();
    task::TaskData::sendTaskEvent(taskData->state, taskData->index);
    boost::asio::post(crow::connections::systemBus->get_io_context(),
                      [taskData] { taskData->match.reset(); });
    spdmMeasurementData.erase(objPath);
}

/**
 * @brief Starts the SPDMGetSignedMeasurements task once the SPDM responder
 *        lookup is done. Returns 404 if the responder does not exist.
 * @param asyncResp Pointer to object holding response data
 * @param id The ComponentIntegrity ID
 * @param slotID The certificate slot to use
 * @param nonceVec The nonce to send to the responder
 * @param indices The measurement indices to request
 * @param payload The task payload taken from the request
 * @param lookupEc The error code of the responder lookup
 * @param responder The services that own the responder object
 */
inline void startSpdmMeasurement(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp, const std::string& id,
    uint8_t slotID, const std::vector<uint8_t>& nonceVec,
    const std::vector<uint8_t>& indices, task::Payload payload,
    const boost::system::error_code& lookupEc,
    const dbus::utility::MapperGetObject& responder)
{
    if (lookupEc && !isObjectMapperNotFound(lookupEc))
    {
        messages::internalError(asyncResp->res);
        return;
    }
    if (lookupEc || responder.empty())
    {
        messages::resourceNotFound(asyncResp->res, "ComponentIntegrity", id);
        return;
    }

    const std::string objPath = std::string(rootSPDMDbusPath) + "/" + id;
    const auto meas = spdmMeasurementData.find(objPath);
    if (meas != spdmMeasurementData.end() && meas->second.measurement.empty())
    {
        messages::serviceTemporarilyUnavailable(
            asyncResp->res, std::to_string(spdmMeasurementTimeout));
        BMCWEB_LOG_DEBUG(
            "Already measurement collection is going on this object", objPath);
        return;
    }
    spdmMeasurementData[objPath] = SPDMMeasurementData{};
    // /data returns only the result of this request once it completes
    lastVerifiedSpdmMeasurements().erase(objPath);

    // create a task to wait for the status property changed signal
    std::shared_ptr<task::TaskData> task = task::TaskData::createTask(
        [id, objPath, nonceVec](
            boost::system::error_code ec, sdbusplus::message::message& msg,
            const std::shared_ptr<task::TaskData>& taskData) {
            if (ec)
            {
                if (ec != boost::asio::error::operation_aborted)
                {
                    taskData->state = "Aborted";
                    taskData->messages.emplace_back(
                        messages::resourceErrorsDetectedFormatError(
                            "GetSignedMeasurement task", ec.message()));
                    taskData->finishTask();
                }
                spdmMeasurementData.erase(objPath);
                return task::completed;
            }

            std::string interface;
            std::map<std::string, dbus::utility::DbusVariantType> props;

            msg.read(interface, props);
            auto it = props.find("Status");
            if (it == props.end())
            {
                BMCWEB_LOG_DEBUG("Did not receive an SPDM Status value");
                return !task::completed;
            }
            auto* value = std::get_if<std::string>(&(it->second));
            if (value == nullptr)
            {
                BMCWEB_LOG_ERROR("Received SPDM Status is not a string");
                return !task::completed;
            }

            if (*value ==
                "xyz.openbmc_project.SPDM.Responder.SPDMStatus.Success")
            {
                // This Success can be from the request that ran before ours.
                // Complete only if the result has our nonce.
                asyncGetSPDMMeasurementData(
                    objPath,
                    [id, objPath, nonceVec,
                     taskData](const SPDMMeasurementData& config,
                               const boost::system::error_code& getEc) {
                        // The task can end before this reply, e.g. on an
                        // Error Status or a failed Refresh.
                        if (taskData->endTime)
                        {
                            return;
                        }
                        if (getEc)
                        {
                            taskData->state = "Aborted";
                            taskData->messages.emplace_back(
                                messages::resourceErrorsDetectedFormatError(
                                    "SPDM measurements", getEc.message()));
                        }
                        else if (!spdmNonceMatches(nonceVec, config.nonce))
                        {
                            // Another caller's result. spdmd rejects a Refresh
                            // while busy, so ours is still running; wait.
                            BMCWEB_LOG_DEBUG(
                                "Ignoring SPDM result on {} from another request",
                                objPath);
                            return;
                        }
                        else if (config.measurement.empty())
                        {
                            taskData->state = "Aborted";
                            taskData->messages.emplace_back(
                                messages::resourceErrorsDetectedFormatError(
                                    "SPDM refresh",
                                    "SignedMeasurements is empty"));
                        }
                        else
                        {
                            std::string dataUri =
                                "/redfish/v1/ComponentIntegrity/" + id +
                                "/Actions/ComponentIntegrity."
                                "SPDMGetSignedMeasurements/data";
                            taskData->payload->httpHeaders.emplace_back(
                                "Location: " + dataUri);
                            setSpdmMeasurementTaskResponse(
                                taskData, std::move(dataUri), config);
                            lastVerifiedSpdmMeasurements()[objPath] = config;
                            taskData->state = "Completed";
                            taskData->percentComplete = 100;
                            taskData->messages.emplace_back(
                                messages::taskCompletedOK(
                                    std::to_string(taskData->index)));
                        }
                        finishSpdmMeasurementTask(taskData, objPath);
                    });
                return !task::completed;
            }
            if (startsWithPrefix(
                    *value,
                    "xyz.openbmc_project.SPDM.Responder.SPDMStatus.Error_"))
            {
                BMCWEB_LOG_ERROR("Received SPDM Error: {}", *value);
                taskData->state = "Aborted";
                taskData->messages.emplace_back(
                    messages::resourceErrorsDetectedFormatError("Status",
                                                                *value));
                taskData->finishTask();
                spdmMeasurementData.erase(objPath);
                return task::completed;
            }
            // other intermediate states are ignored
            BMCWEB_LOG_DEBUG("Ignoring SPDM Status update: {}", *value);
            return !task::completed;
        },
        "type='signal',member='PropertiesChanged',"
        "interface='org.freedesktop.DBus.Properties',"
        "path='" +
            objPath +
            "',"
            "arg0=xyz.openbmc_project.SPDM.Responder");
    task->startTimer(std::chrono::seconds(spdmMeasurementTimeout));
    task->populateResp(asyncResp->res);
    task->payload.emplace(std::move(payload));

    dbus::utility::async_method_call(
        [objPath,
         task](const boost::system::error_code ec, sdbusplus::message_t& msg) {
            // The Status signal can arrive before this reply and end the task.
            if (task->endTime)
            {
                return;
            }
            if (ec)
            {
                BMCWEB_LOG_ERROR("Failed to refresh the SPDM measurement {}",
                                 ec);
                task->state = "Aborted";
                task->messages.emplace_back(
                    messages::resourceErrorsDetectedFormatError(
                        "SPDM refresh",
                        isSpdmResponderBusy(msg) ? "responder is busy; retry"
                                                 : ec.message()));
                finishSpdmMeasurementTask(task, objPath);
                return;
            }
        },
        responder.front().first, objPath, spdmResponderIntf, "Refresh", slotID,
        nonceVec, indices, static_cast<uint32_t>(0));
}

inline void handleSPDMGETSignedMeasurement(
    crow::App& app, const crow::Request& req,
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp, const std::string& id)
{
    std::optional<std::string> nonce;
    std::vector<uint8_t> nonceVec;
    std::optional<uint8_t> slotID;
    std::optional<std::vector<uint8_t>> indices;

    if (!redfish::setUpRedfishRoute(app, req, asyncResp))
    {
        return;
    }
    // the request body should either be empty (or pure whitespace),
    // contain an empty json, or be fully valid
    std::string body = req.body();
    auto [first, last] = std::ranges::remove_if(body, isspace);
    body.erase(first, last);
    if (!body.empty() && body != "{}" &&
        !json_util::readJsonAction(req, asyncResp->res, "Nonce", nonce,
                                   "SlotId", slotID, "MeasurementIndices",
                                   indices))
    {
        messages::unrecognizedRequestBody(asyncResp->res);
        return;
    }

    // If nonce not provided by the client, the SPDM Requester shall
    // generate the nonce. if slotid not provided by the client, the value
    // shall be assumed to be `0` if "MeasurementIndices" not provided by
    // the client, the value shall be assumed to be an array containing a
    // single value of `255`
    if (nonce)
    {
        if (nonce->size() != 64)
        {
            BMCWEB_LOG_ERROR(
                "Invalid length for nonce hex string (should be 64)");
            messages::actionParameterValueError(asyncResp->res, "Nonce",
                                                "SPDMGetSignedMeasurements");
            return;
        }

        try
        {
            nonceVec = redfish::stl_utils::hexStringToVector(*nonce);
        }
        catch ([[maybe_unused]] const std::invalid_argument& e)
        {
            BMCWEB_LOG_ERROR("Invalid character for nonce hex string in {}",
                             *nonce);
            messages::actionParameterValueError(asyncResp->res, "Nonce",
                                                "SPDMGetSignedMeasurements");
            return;
        }
    }
    else
    {
        auto generatedNonce = generateSpdmNonce();
        if (!generatedNonce)
        {
            messages::internalError(asyncResp->res);
            return;
        }
        nonceVec = std::move(*generatedNonce);
    }
    if (!slotID)
    {
        BMCWEB_LOG_DEBUG("SlotID is not given, setting it to default value");
        slotID = 0;
    }
    if (!indices)
    {
        BMCWEB_LOG_DEBUG(
            "MeasurementIndices is not given, setting it to default value");
        indices = std::vector<uint8_t>{};
        indices.value().emplace_back(255);
    }
    else if (indices->empty())
    {
        BMCWEB_LOG_ERROR("Invalid measurement indices vector");
        messages::actionParameterValueError(
            asyncResp->res, "MeasurementIndices", "SPDMGetSignedMeasurements");
        return;
    }

    // Only create a task for a responder that exists
    constexpr std::array<std::string_view, 1> responderIntf = {
        spdmResponderIntf};
    dbus::utility::getDbusObjectReportNotFound(
        std::string(rootSPDMDbusPath) + "/" + id, responderIntf,
        std::bind_front(startSpdmMeasurement, asyncResp, id, *slotID,
                        std::move(nonceVec), std::move(*indices),
                        task::Payload(req)));
}

inline void populateDriveComponentIntegrityTarget(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& spdmObjectPath, const std::string& driveEndpoint)
{
    sdbusplus::object_path drivePath(driveEndpoint);
    const std::string driveID = drivePath.filename();
    dbus::utility::getAssociationEndPoints(
        driveEndpoint + "/chassis",
        [asyncResp, driveID,
         spdmObjectPath](const boost::system::error_code& chassisEc,
                         const dbus::utility::MapperEndPoints& endpoints) {
            if (chassisEc || endpoints.empty())
            {
                BMCWEB_LOG_ERROR(
                    "Unable to get chassis association for drive {}", driveID);
                return;
            }

            sdbusplus::object_path chassisPath(endpoints.front());
            const std::string chassisID = chassisPath.filename();
            sdbusplus::object_path responderPath(spdmObjectPath);
            std::string componentID(
                device_prefix::strip(responderPath.filename()));
            const boost::urls::url driveURI = boost::urls::format(
                "/redfish/v1/Chassis/{}/Drives/{}", chassisID, driveID);
            const boost::urls::url certificateURI = boost::urls::format(
                "/redfish/v1/Chassis/{}/TrustedComponents/{}/Certificates/CertChain",
                chassisID, componentID);

            asyncResp->res.jsonValue["TargetComponentURI"] = driveURI;
            asyncResp->res.jsonValue["SPDM"]["IdentityAuthentication"] = {
                {"ResponderAuthentication",
                 {{"ComponentCertificate", {{"@odata.id", certificateURI}}}}}};
            asyncResp->res.jsonValue["Links"]["ComponentsProtected"] =
                nlohmann::json::array({{{"@odata.id", driveURI}}});
        });
}

inline void populateChassisComponentIntegrityTarget(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& endpoint)
{
    sdbusplus::object_path erotInvObjectPath(endpoint);
    const std::string& objName = erotInvObjectPath.filename();
    boost::urls::url chassisURI =
        boost::urls::format("/redfish/v1/Chassis/{}", objName);
    boost::urls::url certificateURI = boost::urls::format(
        "/redfish/v1/Chassis/{}/Certificates/CertChain", objName);
    asyncResp->res.jsonValue["TargetComponentURI"] = chassisURI;
    asyncResp->res.jsonValue["SPDM"]["IdentityAuthentication"] = {
        {"ResponderAuthentication",
         {{"ComponentCertificate", {{"@odata.id", certificateURI}}}}}};
    getCertificateURI(asyncResp, chassisURI, endpoint);
    std::string objPath = endpoint + "/inventory";
    chassis_utils::getAssociationEndpoints(
        objPath, std::bind_front(handleProtectedEndpoints, asyncResp, objPath));
}

template <typename CallbackFunc>
inline void isDriveSPDMResponder(const std::string& spdmObjectPath,
                                 CallbackFunc&& callback)
{
    chassis_utils::getAssociationEndpoint(
        spdmObjectPath + "/inventory_object",
        [callback = std::forward<CallbackFunc>(
             callback)](const bool& status, const std::string& endpoint) {
            if (!status || endpoint.empty())
            {
                callback(false, endpoint);
                return;
            }

            dbus::utility::getDbusObject(
                endpoint, std::array<std::string_view, 0>{},
                [callback = std::move(callback),
                 endpoint](const boost::system::error_code& ec,
                           const dbus::utility::MapperGetObject& object) {
                    if (ec)
                    {
                        BMCWEB_LOG_ERROR(
                            "Unable to query inventory object {}: {}", endpoint,
                            ec);
                        callback(false, endpoint);
                        return;
                    }

                    bool isDrive = false;
                    for (const auto& service : object)
                    {
                        const std::vector<std::string>& interfaces =
                            service.second;
                        if (std::ranges::find(interfaces,
                                              chassis_utils::driveInvIntf) !=
                            interfaces.end())
                        {
                            isDrive = true;
                            break;
                        }
                    }
                    callback(isDrive, endpoint);
                });
        });
}

inline void afterFindSpdmResponder(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp, const std::string& id,
    const boost::system::error_code& readEc,
    const boost::system::error_code& ec,
    const dbus::utility::MapperGetObject& object)
{
    if (isObjectMapperNotFound(ec) || (!ec && object.empty()))
    {
        // Not an SPDM responder: hand over to the common code.
        nvidia::handleCommonComponentIntegrityGet(asyncResp, id);
        return;
    }
    if (ec)
    {
        BMCWEB_LOG_ERROR("SPDM responder lookup for {} failed: {}", id, ec);
    }
    else
    {
        BMCWEB_LOG_ERROR("SPDM responder {} could not be read: {}", id, readEc);
    }
    messages::internalError(asyncResp->res);
}

/**
 * @brief The SPDM lookup ended with an I/O error: ObjectMapper has no SPDM
 * objects at all (a platform without SPDM, or spdmd not started yet), or the
 * read of a responder failed. Hand over only when the Id is not an SPDM
 * responder.
 */
inline void handleSpdmLookupIoError(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp, const std::string& id,
    const std::string& objectPath, const boost::system::error_code& readEc)
{
    static constexpr std::array<std::string_view, 1> interfaces = {
        spdmResponderIntf};
    dbus::utility::getDbusObjectReportNotFound(
        objectPath, interfaces,
        std::bind_front(afterFindSpdmResponder, asyncResp, id, readEc));
}

inline void requestRoutesComponentIntegrity(App& app)
{
    BMCWEB_ROUTE(app, "/redfish/v1/ComponentIntegrity/")
        .privileges(redfish::privileges::getManagerAccountCollection)
        .methods(boost::beast::http::verb::get)([&app](const crow::Request& req,
                                                       const std::shared_ptr<
                                                           bmcweb::AsyncResp>&
                                                           asyncResp) -> void {
            if (!redfish::setUpRedfishRoute(app, req, asyncResp))
            {
                return;
            }
            asyncResp->res.jsonValue["@odata.id"] =
                "/redfish/v1/ComponentIntegrity";
            asyncResp->res.jsonValue["@odata.type"] =
                "#ComponentIntegrityCollection.ComponentIntegrityCollection";
            asyncResp->res.jsonValue["Name"] = "ComponentIntegrity Collection";
            nvidia::appendCommonComponentIntegrityMembers(asyncResp);

            static constexpr std::array<std::string_view, 1> interface = {
                "xyz.openbmc_project.SPDM.Responder"};

            dbus::utility::getSubTreeReportNotFound(
                rootSPDMDbusPath, 0, interface,
                [asyncResp](
                    const boost::system::error_code& ec,
                    const dbus::utility::MapperGetSubTreeResponse& subtree) {
                    // The link is advertised on every platform, so a platform
                    // with no SPDM responders is an empty collection, not an
                    // error.
                    if (ec && !isObjectMapperNotFound(ec))
                    {
                        messages::internalError(asyncResp->res);
                        return;
                    }
                    nlohmann::json::array_t& memberArray =
                        collection_util::getJsonArray(asyncResp->res.jsonValue,
                                                      "Members");
                    asyncResp->res.jsonValue["Members@odata.count"] =
                        memberArray.size();
                    for (const std::pair<
                             std::string,
                             std::vector<std::pair<std::string,
                                                   std::vector<std::string>>>>&
                             object : subtree)
                    {
                        auto objPathString = object.first;
                        dbus::utility::getProperty<bool>(
                            object.second[0].first, objPathString,
                            "xyz.openbmc_project.Object.Enable", "Enabled",
                            [asyncResp, objPathString](
                                const boost::system::error_code& ec2,
                                const bool& enabled) {
                                if (ec2)
                                {
                                    BMCWEB_LOG_ERROR(
                                        "DBUS response error for enabled property, error={}",
                                        ec2.what());
                                    return;
                                }

                                if (!enabled)
                                {
                                    return;
                                }

                                sdbusplus::object_path objPath(objPathString);
                                nlohmann::json::array_t& currentMembers =
                                    collection_util::getJsonArray(
                                        asyncResp->res.jsonValue, "Members");
                                currentMembers.push_back(
                                    {{"@odata.id",
                                      "/redfish/v1/ComponentIntegrity/" +
                                          objPath.filename()}});
                                asyncResp->res
                                    .jsonValue["Members@odata.count"] =
                                    currentMembers.size();
                            });
                    }
                });
        });

    BMCWEB_ROUTE(app, "/redfish/v1/ComponentIntegrity/<str>/")
        .privileges(redfish::privileges::getComponentIntegrity)
        .methods(
            boost::beast::http::verb::
                get)([&app](const crow::Request& req,
                            const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
                            const std::string& id) -> void {
            if (!redfish::setUpRedfishRoute(app, req, asyncResp))
            {
                return;
            }
            std::string objectPath = std::string(rootSPDMDbusPath) + "/" + id;
            asyncGetSPDMMeasurementData(objectPath, [asyncResp, id, objectPath](
                                                        const SPDMMeasurementData&
                                                            data,
                                                        const boost::system::
                                                            error_code ec) {
                if (ec)
                {
                    if (ec == boost::system::errc::io_error)
                    {
                        handleSpdmLookupIoError(asyncResp, id, objectPath, ec);
                    }
                    else if (ec.value() == EBADR ||
                             ec == boost::system::errc::make_error_code(
                                       boost::system::errc::
                                           no_such_file_or_directory))
                    {
                        // Not an SPDM responder: hand over to the common
                        // code for other ComponentIntegrity objects (TPM).
                        nvidia::handleCommonComponentIntegrityGet(asyncResp,
                                                                  id);
                    }
                    else
                    {
                        messages::internalError(asyncResp->res);
                    }
                    return;
                }

                asyncResp->res.setHeader(boost::beast::http::field::allow,
                                         "GET");
                asyncResp->res.jsonValue = {
                    {"@odata.type",
                     "#ComponentIntegrity.v1_0_0.ComponentIntegrity"},
                    {"@odata.id", "/redfish/v1/ComponentIntegrity/" + id},
                    {"Id", id},
                    {"Name", "SPDM Integrity for " + id},
                    {"ComponentIntegrityType", "SPDM"},
                    {"ComponentIntegrityEnabled", true},
                    {"SPDM",
                     {{"Requester",
                       {{"@odata.id",
                         "/redfish/v1/Managers/" +
                             std::string(BMCWEB_REDFISH_MANAGER_URI_NAME)}}}}},
                    {"Actions",
                     {{"#ComponentIntegrity.SPDMGetSignedMeasurements",
                       {{"target",
                         "/redfish/v1/ComponentIntegrity/" + id +
                             "/Actions/ComponentIntegrity.SPDMGetSignedMeasurements"},
                        {"@Redfish.ActionInfo",
                         "/redfish/v1/ComponentIntegrity/" + id +
                             "/SPDMGetSignedMeasurementsActionInfo"}}}}},
                    {"ComponentIntegrityTypeVersion",
                     getVersionStr(data.version)},
                };

                isDriveSPDMResponder(
                    objectPath,
                    [asyncResp, objectPath](const bool isDrive,
                                            const std::string& endpoint) {
                        if (endpoint.empty())
                        {
                            return;
                        }
                        if (isDrive)
                        {
                            populateDriveComponentIntegrityTarget(
                                asyncResp, objectPath, endpoint);
                            return;
                        }
                        populateChassisComponentIntegrityTarget(asyncResp,
                                                                endpoint);
                    });
            });
        });

    BMCWEB_ROUTE(app, "/redfish/v1/ComponentIntegrity/<str>/")
        .privileges(redfish::privileges::patchComponentIntegrity)
        .methods(boost::beast::http::verb::patch)(std::bind_front(
            nvidia::handleComponentIntegrityPatch, std::ref(app)));

    BMCWEB_ROUTE(app, "/redfish/v1/ComponentIntegrity/<str>/"
                      "Actions/ComponentIntegrity.SPDMGetSignedMeasurements/")
        .privileges(redfish::privileges::postComponentIntegrity)
        .methods(boost::beast::http::verb::post)(
            std::bind_front(handleSPDMGETSignedMeasurement, std::ref(app)));

    BMCWEB_ROUTE(app,
                 "/redfish/v1/ComponentIntegrity/<str>/"
                 "Actions/ComponentIntegrity.SPDMGetSignedMeasurements/data/")
        .privileges(redfish::privileges::getComponentIntegrity)
        .methods(
            boost::beast::http::verb::
                get)([&app](const crow::Request& req,
                            const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
                            const std::string& id) {
            if (!redfish::setUpRedfishRoute(app, req, asyncResp))
            {
                return;
            }
            const std::string objPath =
                std::string(rootSPDMDbusPath) + "/" + id;
            // spdmd keeps only its latest result, which can be another
            // caller's (e.g. a debug token request). Return only a result
            // whose nonce matched a measurement Task.
            const auto& verifiedResults = lastVerifiedSpdmMeasurements();
            const auto verified = verifiedResults.find(objPath);
            if (verified == verifiedResults.end())
            {
                messages::resourceNotFound(
                    asyncResp->res, "SPDMGetSignedMeasurementsResponse", id);
                return;
            }
            const SPDMMeasurementData& config = verified->second;
            asyncResp->res.jsonValue["@odata.type"] =
                "#ComponentIntegrity.v1_0_0.SPDMGetSignedMeasurementsResponse";
            asyncResp->res.jsonValue["SignedMeasurements"] = config.measurement;
            asyncResp->res.jsonValue["Version"] = getVersionStr(config.version);
            asyncResp->res.jsonValue["HashingAlgorithm"] = config.hashAlgo;
            asyncResp->res.jsonValue["SigningAlgorithm"] = config.signAlgo;
        });

    BMCWEB_ROUTE(app, "/redfish/v1/ComponentIntegrity/<str>/"
                      "SPDMGetSignedMeasurementsActionInfo/")
        .privileges(redfish::privileges::getActionInfo)
        .methods(
            boost::beast::http::verb::
                get)([&app](const crow::Request& req,
                            const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
                            const std::string& compIntegrityID) {
            if (!redfish::setUpRedfishRoute(app, req, asyncResp))
            {
                return;
            }
            constexpr std::array<std::string_view, 1> interfaces = {
                spdmResponderIntf};
            dbus::utility::getSubTreePaths(
                rootSPDMDbusPath, 0, interfaces,
                [compIntegrityID, asyncResp](
                    const boost::system::error_code& ec,
                    const dbus::utility::MapperGetSubTreePathsResponse& resp) {
                    if (ec)
                    {
                        BMCWEB_LOG_ERROR("GetSubTreePaths error: {}", ec);
                        messages::internalError(asyncResp->res);
                        return;
                    }
                    if (resp.empty())
                    {
                        BMCWEB_LOG_ERROR(
                            "No objects with SPDM interface found for {}",
                            compIntegrityID);
                        messages::resourceMissingAtURI(
                            asyncResp->res,
                            boost::urls::format(
                                "/redfish/v1/ComponentIntegrity/{}/SPDMGetSignedMeasurementsActionInfo",
                                compIntegrityID));
                        return;
                    }
                    bool found{};
                    for (const auto& path : resp)
                    {
                        if (path.find(compIntegrityID) != std::string::npos)
                        {
                            found = true;
                            break;
                        }
                    }
                    if (!found)
                    {
                        BMCWEB_LOG_ERROR(
                            "SPDM interface not implemented for {}",
                            compIntegrityID);
                        messages::resourceMissingAtURI(
                            asyncResp->res,
                            boost::urls::format(
                                "/redfish/v1/ComponentIntegrity/{}/SPDMGetSignedMeasurementsActionInfo",
                                compIntegrityID));
                        return;
                    }
                    asyncResp->res.jsonValue = {
                        {"@odata.type", "#ActionInfo.v1_1_2.ActionInfo"},
                        {"@odata.id",
                         "/redfish/v1/ComponentIntegrity/" + compIntegrityID +
                             "/SPDMGetSignedMeasurementsActionInfo"},
                        {"Name", "SPDMGetSignedMeasurementsActionInfo"},
                        {"Id", "SPDMGetSignedMeasurementsActionInfo"},
                        {"Parameters",
                         {{{"Name", "MeasurementIndices"},
                           {"Required", false},
                           {"DataType", "NumberArray"},
                           {"MinimumValue", 0},
                           {"MaximumValue", 255}},
                          {{"Name", "Nonce"},
                           {"Required", false},
                           {"DataType", "String"}},
                          {{"Name", "SlotId"},
                           {"Required", false},
                           {"DataType", "Number"},
                           {"MinimumValue", 0},
                           {"MaximumValue", 7}}}}};
                });
        });

} // routes component integrity

} // namespace redfish
