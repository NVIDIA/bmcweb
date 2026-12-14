// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright NVIDIA Authors
#pragma once

#include "app.hpp"
#include "async_resp.hpp"
#include "dbus_utility.hpp"
#include "error_messages.hpp"
#include "logging.hpp"
#include "query.hpp"
#include "utility.hpp"
#include "utils/json_utils.hpp"
#include "utils/privilege_utils.hpp"
#include "utils/time_utils.hpp"

#include <nlohmann/json.hpp>
#include <sdbusplus/message.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace redfish::nvidia
{

constexpr const char* componentIntegrityRootPath =
    "/xyz/openbmc_project/component_integrity";
constexpr const char* tpmMeasurementSetIntf =
    "xyz.openbmc_project.Attestation.TPMMeasurementSet";
constexpr std::string_view tcgAlgorithmPrefix = "TPM_ALG_";
constexpr std::string_view tpmMeasurementsProperty =
    "TPM/MeasurementSet/Measurements";

using TpmMeasurementEntry =
    std::map<std::string, std::variant<uint32_t, std::string,
                                       std::vector<uint8_t>, uint64_t>>;
using TpmMeasurementList = std::vector<TpmMeasurementEntry>;

/**
 * @brief Find the TPM component integrity object for an Id.
 *
 * Matches on the TPMMeasurementSet interface, which only a TPM component
 * integrity object carries, since SPDM responders may publish
 * ComponentIntegrity in the same namespace. Only the object mapper is asked,
 * so a stalled owning service cannot delay the caller.
 *
 * @param id        ComponentIntegrity Id, the object leaf name
 * @param callback  called with the owning service, or an empty string if the
 *                  Id is not a TPM component integrity object
 */
inline void findTpmComponentIntegrity(
    const std::string& id,
    const std::function<void(const std::string&)>& callback)
{
    const std::string path = std::string(componentIntegrityRootPath) + "/" + id;
    constexpr std::array<std::string_view, 1> interfaces = {
        tpmMeasurementSetIntf};
    dbus::utility::getDbusObject(
        path, interfaces,
        [callback](const boost::system::error_code& ec,
                   const dbus::utility::MapperGetObject& object) {
            if (ec || object.empty())
            {
                callback("");
                return;
            }
            callback(object.begin()->first);
        });
}

/**
 * @brief Convert one TPM measurement from D-Bus to its Redfish form.
 * @param[out] item - the Redfish measurement; left empty if the entry misses
 * a required field
 * @return false if a field has the wrong type
 */
inline bool tpmMeasurementToJson(const TpmMeasurementEntry& entry,
                                 nlohmann::json::object_t& item)
{
    const uint32_t* pcr = nullptr;
    const std::string* algorithm = nullptr;
    const std::vector<uint8_t>* digest = nullptr;
    const uint64_t* updated = nullptr;
    bool typeError = false;
    for (const auto& [key, value] : entry)
    {
        if (key == "Pcr")
        {
            pcr = std::get_if<uint32_t>(&value);
            typeError = typeError || pcr == nullptr;
        }
        else if (key == "HashAlgorithm")
        {
            algorithm = std::get_if<std::string>(&value);
            typeError = typeError || algorithm == nullptr;
        }
        else if (key == "Digest")
        {
            digest = std::get_if<std::vector<uint8_t>>(&value);
            typeError = typeError || digest == nullptr;
        }
        else if (key == "Updated")
        {
            updated = std::get_if<uint64_t>(&value);
            typeError = typeError || updated == nullptr;
        }
    }
    if (typeError)
    {
        return false;
    }
    if (pcr == nullptr || algorithm == nullptr || digest == nullptr)
    {
        BMCWEB_LOG_ERROR("Skipping incomplete TPM measurement");
        return true;
    }
    item["PCR"] = *pcr;
    item["MeasurementHashAlgorithm"] =
        std::string(tcgAlgorithmPrefix) + *algorithm;
    const std::string raw(digest->begin(), digest->end());
    item["Measurement"] = crow::utility::base64encode(raw);
    if (updated != nullptr && *updated != 0)
    {
        item["LastUpdated"] = redfish::time_utils::getDateTimeUintMs(*updated);
    }
    return true;
}

inline void afterGetTpmMeasurements(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const boost::system::error_code& ec, const TpmMeasurementList& measurements)
{
    if (ec)
    {
        if (ec.value() == EBADR)
        {
            BMCWEB_LOG_DEBUG("No TPM measurement set: {}", ec);
            return;
        }
        BMCWEB_LOG_ERROR("Measurements read failed: {}", ec);
        messages::internalError(asyncResp->res);
        return;
    }
    nlohmann::json::array_t entries;
    for (const TpmMeasurementEntry& entry : measurements)
    {
        nlohmann::json::object_t item;
        if (!tpmMeasurementToJson(entry, item))
        {
            BMCWEB_LOG_ERROR("TPM measurement field has wrong type");
            messages::internalError(asyncResp->res);
            return;
        }
        if (!item.empty())
        {
            entries.emplace_back(std::move(item));
        }
    }
    asyncResp->res.jsonValue["TPM"]["MeasurementSet"]["Measurements"] =
        std::move(entries);
}

/**
 * @brief Fill the PCR measurement set the host provisioned for a TPM
 * component integrity resource. Called by the common ComponentIntegrity code
 * when Type is TPM and the TPM is enabled.
 */
inline void getTpmProvisionedData(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& service, const std::string& path)
{
    dbus::utility::getProperty<TpmMeasurementList>(
        service, path, tpmMeasurementSetIntf, "Measurements",
        std::bind_front(afterGetTpmMeasurements, asyncResp));
}

inline void afterUpdateTpmMeasurements(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const boost::system::error_code& ec, sdbusplus::message_t& msg)
{
    if (ec)
    {
        const sd_bus_error* dbusError = msg.get_error();
        if (dbusError != nullptr && dbusError->name != nullptr &&
            std::string_view(dbusError->name) ==
                "xyz.openbmc_project.Common.Error.InvalidArgument")
        {
            messages::propertyValueError(asyncResp->res,
                                         tpmMeasurementsProperty);
            return;
        }
        BMCWEB_LOG_ERROR("UpdateMeasurements failed: {}", ec);
        messages::internalError(asyncResp->res);
        return;
    }
    asyncResp->res.result(boost::beast::http::status::no_content);
}

/**
 * @brief Send a validated-shape measurement set to smbios-mdr.
 */
inline void updateTpmMeasurements(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& service, const std::string& id,
    const TpmMeasurementList& measurements)
{
    const std::string path = std::string(componentIntegrityRootPath) + "/" + id;
    dbus::utility::async_method_call(
        asyncResp,
        [asyncResp](const boost::system::error_code& ec,
                    sdbusplus::message_t& msg) {
            afterUpdateTpmMeasurements(asyncResp, ec, msg);
        },
        service, path, tpmMeasurementSetIntf, "UpdateMeasurements",
        measurements);
}

/**
 * @brief Convert the Redfish measurement entries to the D-Bus shape.
 * @return false, with an error in the response, if an entry is malformed
 */
inline bool toTpmMeasurementList(
    crow::Response& res, std::vector<nlohmann::json::object_t>& requested,
    TpmMeasurementList& measurements)
{
    measurements.reserve(requested.size());
    for (size_t i = 0; i < requested.size(); ++i)
    {
        uint32_t pcr = 0;
        std::string algorithm;
        std::string encoded;
        if (!json_util::readJsonObject(requested[i], res, "PCR", pcr,
                                       "MeasurementHashAlgorithm", algorithm,
                                       "Measurement", encoded))
        {
            return false;
        }
        std::string digest;
        if (!crow::utility::base64Decode(encoded, digest))
        {
            messages::propertyValueFormatError(
                res, encoded,
                std::string(tpmMeasurementsProperty) + "/" + std::to_string(i) +
                    "/Measurement");
            return false;
        }
        if (algorithm.starts_with(tcgAlgorithmPrefix))
        {
            algorithm.erase(0, tcgAlgorithmPrefix.size());
        }
        TpmMeasurementEntry entry;
        entry["Pcr"] = pcr;
        entry["HashAlgorithm"] = std::move(algorithm);
        entry["Digest"] = std::vector<uint8_t>(digest.begin(), digest.end());
        measurements.emplace_back(std::move(entry));
    }
    return true;
}

/** @brief A TPM measurement PATCH, kept across the async lookups. */
struct TpmPatchRequest
{
    std::string id;
    std::optional<nlohmann::json::object_t> body;
    boost::beast::http::status parseStatus{};
    nlohmann::json parseError;
};

inline void afterCheckTpmPatchUser(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::shared_ptr<TpmPatchRequest>& request, const std::string& service,
    const boost::system::error_code& ec, bool isHostInterfaceUser)
{
    if (ec || !isHostInterfaceUser)
    {
        BMCWEB_LOG_WARNING(
            "TPM measurement PATCH refused: caller is not in redfish-hostiface");
        messages::insufficientPrivilege(asyncResp->res);
        return;
    }
    if (!request->body)
    {
        asyncResp->res.result(request->parseStatus);
        asyncResp->res.jsonValue = std::move(request->parseError);
        return;
    }
    std::vector<nlohmann::json::object_t> requested;
    if (!json_util::readJsonObject(*request->body, asyncResp->res,
                                   "TPM/MeasurementSet/Measurements",
                                   requested))
    {
        return;
    }
    if (requested.empty())
    {
        messages::propertyValueError(asyncResp->res, tpmMeasurementsProperty);
        return;
    }
    TpmMeasurementList measurements;
    if (!toTpmMeasurementList(asyncResp->res, requested, measurements))
    {
        return;
    }
    updateTpmMeasurements(asyncResp, service, request->id, measurements);
}

inline void afterFindTpmForPatch(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::shared_ptr<TpmPatchRequest>& request,
    const std::string& username, const std::string& service)
{
    if (service.empty())
    {
        asyncResp->res.setHeader(boost::beast::http::field::allow, "GET");
        messages::operationNotAllowed(asyncResp->res);
        return;
    }
    privilege_utils::isRedfishHostInterfaceUser(
        username,
        [asyncResp, request, service](const boost::system::error_code& ec,
                                      bool isHostInterfaceUser) {
            afterCheckTpmPatchUser(asyncResp, request, service, ec,
                                   isHostInterfaceUser);
        });
}

/**
 * @brief PATCH of TPM measurements by the host firmware.
 *
 * TPM.MeasurementSet.Measurements is read only in the schema. This is a
 * recorded deviation, accepted only from users in the redfish-hostiface group
 * (the in band host firmware), on top of the ConfigureManager route
 * privilege. bmcweb checks the payload shape; smbios-mdr validates content.
 */
inline void handleComponentIntegrityPatch(
    crow::App& app, const crow::Request& req,
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp, const std::string& id)
{
    if (!redfish::setUpRedfishRoute(app, req, asyncResp))
    {
        return;
    }
    // Without a session the user is unknown and a TPM PATCH is refused with
    // 403. Other Ids answer 405 as before this route existed, so the check
    // is not done here.
    std::string username;
    if (req.session != nullptr)
    {
        username = req.session->username;
    }

    auto request = std::make_shared<TpmPatchRequest>();
    request->id = id;
    crow::Response parseResponse;
    request->body = json_util::readJsonPatchHelper(req, parseResponse);
    request->parseStatus = parseResponse.result();
    request->parseError = std::move(parseResponse.jsonValue);

    findTpmComponentIntegrity(
        id,
        std::bind_front(afterFindTpmForPatch, asyncResp, request, username));
}

} // namespace redfish::nvidia
