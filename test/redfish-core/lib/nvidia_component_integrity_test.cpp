// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright NVIDIA Authors

#include "generated/enums/component_integrity.hpp"
#include "http_response.hpp"
#include "nvidia_component_integrity.hpp"
#include "nvidia_component_integrity_common.hpp"

#include <boost/beast/http/status.hpp>
#include <nlohmann/json.hpp>

#include <cstdint>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace redfish::nvidia
{
namespace
{

TEST(TpmMeasurementToJson, CompleteEntry)
{
    TpmMeasurementEntry entry;
    entry["Pcr"] = uint32_t{7};
    entry["HashAlgorithm"] = std::string("SHA256");
    entry["Digest"] = std::vector<uint8_t>{0x01, 0x02, 0x03};
    nlohmann::json::object_t item;
    ASSERT_TRUE(tpmMeasurementToJson(entry, item));
    EXPECT_EQ(item["PCR"], 7);
    EXPECT_EQ(item["MeasurementHashAlgorithm"], "TPM_ALG_SHA256");
    EXPECT_EQ(item["Measurement"], "AQID");
    EXPECT_FALSE(item.contains("LastUpdated"));
}

TEST(TpmMeasurementToJson, LastUpdatedOnlyWhenSet)
{
    TpmMeasurementEntry entry;
    entry["Pcr"] = uint32_t{0};
    entry["HashAlgorithm"] = std::string("SHA256");
    entry["Digest"] = std::vector<uint8_t>{0x00};
    entry["Updated"] = uint64_t{0};
    nlohmann::json::object_t item;
    ASSERT_TRUE(tpmMeasurementToJson(entry, item));
    EXPECT_FALSE(item.contains("LastUpdated"));

    entry["Updated"] = uint64_t{1000};
    nlohmann::json::object_t updated;
    ASSERT_TRUE(tpmMeasurementToJson(entry, updated));
    EXPECT_TRUE(updated.contains("LastUpdated"));
}

TEST(TpmMeasurementToJson, IncompleteEntryIsSkipped)
{
    TpmMeasurementEntry entry;
    entry["Pcr"] = uint32_t{1};
    entry["HashAlgorithm"] = std::string("SHA256");
    nlohmann::json::object_t item;
    EXPECT_TRUE(tpmMeasurementToJson(entry, item));
    EXPECT_TRUE(item.empty());
}

TEST(TpmMeasurementToJson, WrongTypeFails)
{
    TpmMeasurementEntry entry;
    entry["Pcr"] = std::string("7");
    entry["HashAlgorithm"] = std::string("SHA256");
    entry["Digest"] = std::vector<uint8_t>{0x01};
    nlohmann::json::object_t item;
    EXPECT_FALSE(tpmMeasurementToJson(entry, item));
}

TEST(DbusVerificationStatusToRedfish, MapsSuccessAndFailedOnly)
{
    const std::string prefix =
        "xyz.openbmc_project.Attestation.IdentityAuthentication.VerificationStatus.";
    EXPECT_EQ(dbusVerificationStatusToRedfish(prefix + "Success"),
              component_integrity::VerificationStatus::Success);
    EXPECT_EQ(dbusVerificationStatusToRedfish(prefix + "Failed"),
              component_integrity::VerificationStatus::Failed);
    EXPECT_EQ(dbusVerificationStatusToRedfish(prefix + "Unknown"),
              component_integrity::VerificationStatus::Invalid);
}

TEST(DbusTypeToRedfishType, MapsKnownTypes)
{
    const std::string prefix =
        "xyz.openbmc_project.Attestation.ComponentIntegrity.SecurityTechnologyType.";
    EXPECT_EQ(dbusTypeToRedfishType(prefix + "TPM"),
              component_integrity::ComponentIntegrityType::TPM);
    EXPECT_EQ(dbusTypeToRedfishType(prefix + "SPDM"),
              component_integrity::ComponentIntegrityType::SPDM);
    EXPECT_EQ(dbusTypeToRedfishType(prefix + "OEM"),
              component_integrity::ComponentIntegrityType::OEM);
    EXPECT_EQ(dbusTypeToRedfishType("bogus"),
              component_integrity::ComponentIntegrityType::Invalid);
}

TEST(ToTpmMeasurementList, ConvertsAndStripsAlgorithmPrefix)
{
    nlohmann::json::object_t requestEntry;
    requestEntry["PCR"] = 3;
    requestEntry["MeasurementHashAlgorithm"] = "TPM_ALG_SHA384";
    requestEntry["Measurement"] = "AQID";
    std::vector<nlohmann::json::object_t> requested{requestEntry};
    crow::Response res;
    TpmMeasurementList measurements;
    ASSERT_TRUE(toTpmMeasurementList(res, requested, measurements));
    ASSERT_EQ(measurements.size(), 1U);
    EXPECT_EQ(std::get<uint32_t>(measurements[0]["Pcr"]), 3U);
    EXPECT_EQ(std::get<std::string>(measurements[0]["HashAlgorithm"]),
              "SHA384");
    EXPECT_EQ(std::get<std::vector<uint8_t>>(measurements[0]["Digest"]),
              (std::vector<uint8_t>{0x01, 0x02, 0x03}));
}

TEST(ToTpmMeasurementList, RejectsBadBase64)
{
    nlohmann::json::object_t requestEntry;
    requestEntry["PCR"] = 0;
    requestEntry["MeasurementHashAlgorithm"] = "SHA256";
    requestEntry["Measurement"] = "A=B=";
    std::vector<nlohmann::json::object_t> requested{requestEntry};
    crow::Response res;
    TpmMeasurementList measurements;
    EXPECT_FALSE(toTpmMeasurementList(res, requested, measurements));
    EXPECT_EQ(res.result(), boost::beast::http::status::bad_request);
}

} // namespace
} // namespace redfish::nvidia
