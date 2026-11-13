// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES.
// All rights reserved.

#include "security_policy.hpp"

#include <boost/url/url.hpp>
#include <nlohmann/json.hpp>

#include <gtest/gtest.h>

namespace redfish::security_policy
{
namespace
{

TEST(SecurityPolicy, BodyLinksTlsClientTrustedCertificates)
{
    nlohmann::json json;
    fillSecurityPolicy(json, "bmc");

    EXPECT_EQ(json["@odata.id"], "/redfish/v1/Managers/bmc/SecurityPolicy");
    EXPECT_EQ(json["@odata.type"], "#SecurityPolicy.v1_0_0.SecurityPolicy");
    EXPECT_EQ(json["Id"], "SecurityPolicy");
    EXPECT_EQ(json["Name"], "Security Policy");
    EXPECT_EQ(
        json["TLS"]["Client"]["TrustedCertificates"]["@odata.id"],
        "/redfish/v1/Managers/bmc/SecurityPolicy/TLS/Client/TrustedCertificates");
    EXPECT_FALSE(json["TLS"].contains("Server"));
    EXPECT_FALSE(json["TLS"]["Client"].contains("RevokedCertificates"));
    EXPECT_FALSE(json["TLS"]["Client"].contains("VerifyCertificate"));
}

TEST(SecurityPolicy, TrustedCertificateUrls)
{
    EXPECT_EQ(
        trustedCertificatesUrl("bmc").buffer(),
        "/redfish/v1/Managers/bmc/SecurityPolicy/TLS/Client/TrustedCertificates");
    EXPECT_EQ(
        trustedCertificateUrl("bmc", "1").buffer(),
        "/redfish/v1/Managers/bmc/SecurityPolicy/TLS/Client/TrustedCertificates/1");
}

} // namespace
} // namespace redfish::security_policy
