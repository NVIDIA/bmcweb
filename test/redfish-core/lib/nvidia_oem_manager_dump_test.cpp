// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES.
// All rights reserved.

#include "bmcweb_config.h"

#include "async_resp.hpp"
#include "dbus_utility.hpp"
#include "nvidia_log_services.hpp"

#include <boost/beast/http/status.hpp>
#include <sdbusplus/message/native_types.hpp>

#include <cstdint>
#include <memory>
#include <string>

#include <gtest/gtest.h>

namespace redfish
{
namespace
{

constexpr const char* bmcDumpTypePrefix =
    "xyz.openbmc_project.Dump.Entry.BMC.AdditionalType.";

dbus::utility::ManagedObjectType::value_type bmcDumpEntry(
    const dbus::utility::DBusPropertiesMap& properties)
{
    dbus::utility::ManagedObjectType::value_type object;
    object.first = sdbusplus::message::object_path(
        "/xyz/openbmc_project/dump/bmc/entry/1");
    object.second.emplace_back("xyz.openbmc_project.Dump.Entry.BMC",
                               properties);
    return object;
}

dbus::utility::ManagedObjectType::value_type bmcDumpEntryWithType(
    const std::string& leaf)
{
    return bmcDumpEntry(
        {{"AdditionalTypeName", std::string(bmcDumpTypePrefix) + leaf}});
}

// AdditionalTypeName is newer than Dump.Entry.BMC, so a missing property is
// a standard Manager dump and never an error.
TEST(BmcDumpAdditionalTypeName, MissingPropertyIsEmpty)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    EXPECT_EQ(readBmcDumpAdditionalTypeName(asyncResp, bmcDumpEntry({})), "");
    EXPECT_EQ(asyncResp->res.result(), boost::beast::http::status::ok);
}

TEST(BmcDumpAdditionalTypeName, NoneIsEmpty)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    EXPECT_EQ(
        readBmcDumpAdditionalTypeName(asyncResp, bmcDumpEntryWithType("None")),
        "");
    EXPECT_EQ(asyncResp->res.result(), boost::beast::http::status::ok);
}

// With vhmc-host disabled nothing is read: the entry stays Manager.
TEST(BmcDumpAdditionalTypeName, OemTypeReturnsLeaf)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    std::string type = readBmcDumpAdditionalTypeName(
        asyncResp, bmcDumpEntryWithType("ContainerRuntimeMetrics"));
    if constexpr (BMCWEB_VHMC_HOST)
    {
        EXPECT_EQ(type, "ContainerRuntimeMetrics");
    }
    else
    {
        EXPECT_EQ(type, "");
    }
    EXPECT_EQ(asyncResp->res.result(), boost::beast::http::status::ok);
}

// Only Dump.Entry.BMC carries the OEM type; the same property name on
// another interface of the entry is not read.
TEST(BmcDumpAdditionalTypeName, OtherInterfaceIsIgnored)
{
    dbus::utility::ManagedObjectType::value_type object = bmcDumpEntry({});
    object.second.emplace_back(
        "xyz.openbmc_project.Dump.Entry",
        dbus::utility::DBusPropertiesMap{
            {"AdditionalTypeName",
             std::string(bmcDumpTypePrefix) + "ContainerRuntimeMetrics"}});
    object.second.emplace_back(
        "xyz.openbmc_project.Dump.Entry.System",
        dbus::utility::DBusPropertiesMap{
            {"AdditionalTypeName", static_cast<uint64_t>(1)}});
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    EXPECT_EQ(readBmcDumpAdditionalTypeName(asyncResp, object), "");
    EXPECT_EQ(asyncResp->res.result(), boost::beast::http::status::ok);
}

// A present property of the wrong type is a D-Bus type mismatch: 500.
// With vhmc-host disabled nothing is read, so the response stays 200.
TEST(BmcDumpAdditionalTypeName, NonStringIsInternalError)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    EXPECT_EQ(readBmcDumpAdditionalTypeName(
                  asyncResp, bmcDumpEntry({{"AdditionalTypeName",
                                            static_cast<uint64_t>(1)}})),
              "");
    if constexpr (BMCWEB_VHMC_HOST)
    {
        EXPECT_EQ(asyncResp->res.result(),
                  boost::beast::http::status::internal_server_error);
    }
    else
    {
        EXPECT_EQ(asyncResp->res.result(), boost::beast::http::status::ok);
    }
}

} // namespace
} // namespace redfish
