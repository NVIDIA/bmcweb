// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES.
// All rights reserved.

#include "bmcweb_config.h"

#include "nvidia_certificate_service.hpp"

#include <boost/url/parse.hpp>
#include <boost/url/url.hpp>
#include <sdbusplus/message/native_types.hpp>

#include <optional>
#include <string>

#include <gtest/gtest.h>

namespace redfish::nvidia::nvidia_certs
{
namespace
{

boost::urls::url parse(const std::string& s)
{
    return *boost::urls::parse_relative_ref(s);
}

const std::string manager(BMCWEB_REDFISH_MANAGER_URI_NAME);

// CertificateLocations lists every member of the TLS client trust store when
// its routes are built, at the URI those routes serve.
TEST(NvidiaCertificateLocations, TlsClientTrustStoreMember)
{
    std::optional<boost::urls::url> url = certificateUrl(
        sdbusplus::message::object_path(tlsClientTrustObjectPath), "3");
    if constexpr (BMCWEB_NVIDIA_NST_SECURITY_POLICY)
    {
        ASSERT_TRUE(url.has_value());
        EXPECT_EQ(url->buffer(),
                  "/redfish/v1/Managers/" + manager +
                      "/SecurityPolicy/TLS/Client/TrustedCertificates/3");
    }
    else
    {
        EXPECT_FALSE(url.has_value());
    }
}

TEST(NvidiaCertificateLocations, NstClientStoreMember)
{
    std::optional<boost::urls::url> url = certificateUrl(
        sdbusplus::message::object_path(nstClientObjectPath), "1");
    if constexpr (BMCWEB_NVIDIA_NST_CLIENT_CERTIFICATES)
    {
        ASSERT_TRUE(url.has_value());
        EXPECT_EQ(url->buffer(), "/redfish/v1/Managers/" + manager +
                                     "/Oem/Nvidia/NST/ClientCertificates/1");
    }
    else
    {
        EXPECT_FALSE(url.has_value());
    }
}

TEST(NvidiaCertificateLocations, OtherStoresAreNotNvidiaStores)
{
    EXPECT_FALSE(
        certificateUrl(sdbusplus::message::object_path(
                           "/xyz/openbmc_project/certs/authority/truststore"),
                       "1")
            .has_value());
    // a store whose name only starts like the TLS client trust store
    EXPECT_FALSE(
        certificateUrl(sdbusplus::message::object_path(
                           std::string(tlsClientTrustObjectPath) + "2"),
                       "1")
            .has_value());
}

TEST(NvidiaReplaceCertificate, TrustedCertificateMember)
{
    std::string id;
    std::optional<Store> store =
        replaceTarget(parse("/redfish/v1/Managers/" + manager +
                            "/SecurityPolicy/TLS/Client/TrustedCertificates/2"),
                      id);
    if constexpr (BMCWEB_NVIDIA_NST_SECURITY_POLICY)
    {
        ASSERT_TRUE(store.has_value());
        EXPECT_EQ(id, "2");
        EXPECT_EQ(store->service, tlsClientTrustServiceName);
        EXPECT_EQ(store->path.str, tlsClientTrustObjectPath);
    }
    else
    {
        EXPECT_FALSE(store.has_value());
    }
}

TEST(NvidiaReplaceCertificate, NstClientCertificateMember)
{
    std::string id;
    std::optional<Store> store =
        replaceTarget(parse("/redfish/v1/Managers/" + manager +
                            "/Oem/Nvidia/NST/ClientCertificates/1"),
                      id);
    if constexpr (BMCWEB_NVIDIA_NST_CLIENT_CERTIFICATES)
    {
        ASSERT_TRUE(store.has_value());
        EXPECT_EQ(id, "1");
        EXPECT_EQ(store->service, nstClientServiceName);
        EXPECT_EQ(store->path.str, nstClientObjectPath);
    }
    else
    {
        EXPECT_FALSE(store.has_value());
    }
}

// GenerateCSR targets the NST client certificates (the key is generated and
// kept on the BMC), never the CA trust collection.
TEST(NvidiaGenerateCsr, NstClientCertificatesOnly)
{
    std::optional<Store> client = nvidiaCsrTarget(
        "/redfish/v1/Managers/" + manager +
        "/Oem/Nvidia/NST/ClientCertificates");
    if constexpr (BMCWEB_NVIDIA_NST_CLIENT_CERTIFICATES)
    {
        ASSERT_TRUE(client.has_value());
        EXPECT_EQ(client->service, nstClientServiceName);
        EXPECT_EQ(client->path.str, nstClientObjectPath);
    }
    else
    {
        EXPECT_FALSE(client.has_value());
    }
    EXPECT_FALSE(
        nvidiaCsrTarget("/redfish/v1/Managers/" + manager +
                        "/SecurityPolicy/TLS/Client/TrustedCertificates")
            .has_value());
    EXPECT_FALSE(nvidiaCsrTarget("/redfish/v1/Managers/" + manager +
                                 "/Oem/Nvidia/NST/ClientCertificates/1")
                     .has_value()); // a member, not the collection
    EXPECT_FALSE(nvidiaCsrTarget("/redfish/v1/Managers/not_this_manager/Oem/"
                                 "Nvidia/NST/ClientCertificates")
                     .has_value());
    EXPECT_FALSE(nvidiaCsrTarget("%%not a uri").has_value());
}

TEST(NvidiaReplaceCertificate, OtherUrisAreNotNvidiaMembers)
{
    std::string id;
    EXPECT_FALSE(
        replaceTarget(parse("/redfish/v1/Managers/" + manager +
                            "/SecurityPolicy/TLS/Client/TrustedCertificates"),
                      id)
            .has_value()); // the collection, not a member
    EXPECT_FALSE(
        replaceTarget(parse("/redfish/v1/Managers/not_this_manager/"
                            "SecurityPolicy/TLS/Client/TrustedCertificates/1"),
                      id)
            .has_value());
    EXPECT_FALSE(replaceTarget(parse("/redfish/v1/Managers/" + manager +
                                     "/Truststore/Certificates/1"),
                               id)
                     .has_value());
}

} // namespace
} // namespace redfish::nvidia::nvidia_certs
