// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright OpenBMC Authors
#include "async_resp.hpp"
#include "dbus_utility.hpp"
#include "log_services.hpp"
#include "utils/dump_utils.hpp"

#include <boost/beast/http/status.hpp>
#include <boost/system/errc.hpp>
#include <boost/system/error_code.hpp>
#include <nlohmann/json.hpp>
#include <sdbusplus/message/native_types.hpp>

#include <cstdint>
#include <memory>
#include <string>
#include <utility>

#include <gtest/gtest.h>

namespace redfish
{
namespace
{

TEST(LogServicesDumpServiceTest, LogServicesInvalidDumpServiceGetReturnsError)
{
    auto shareAsyncResp = std::make_shared<bmcweb::AsyncResp>();
    dump_utils::getDumpServiceInfo(shareAsyncResp, "Invalid");
    EXPECT_EQ(shareAsyncResp->res.result(),
              boost::beast::http::status::internal_server_error);
}

// A mapper failure is a genuine server-side error, so clearDump must report
// 500 InternalError rather than treating it as an unsupported dump type.
TEST(LogServicesDumpClearTest, MapperErrorReturnsInternalError)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    boost::system::error_code ec =
        boost::system::errc::make_error_code(boost::system::errc::io_error);
    handleDumpClearSubTreePaths(asyncResp, "FaultLog", ec, {});
    EXPECT_EQ(asyncResp->res.result(),
              boost::beast::http::status::internal_server_error);
}

// When the mapper succeeds but the dump object is not present (e.g. FaultLog on
// a platform that does not back it), clearDump must return 404
// ResourceNotFound.
TEST(LogServicesDumpClearTest, MissingDumpPathReturnsResourceNotFound)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    dbus::utility::MapperGetSubTreePathsResponse subTreePaths = {
        "/xyz/openbmc_project/dump/bmc", "/xyz/openbmc_project/dump/system"};
    handleDumpClearSubTreePaths(asyncResp, "FaultLog",
                                boost::system::error_code{}, subTreePaths);
    EXPECT_EQ(asyncResp->res.result(), boost::beast::http::status::not_found);
}

TEST(LogServicesDumpClearTest, DumpTypeSupportedWhenPathPresent)
{
    dbus::utility::MapperGetSubTreePathsResponse subTreePaths = {
        "/xyz/openbmc_project/dump/bmc", "/xyz/openbmc_project/dump/faultlog"};
    EXPECT_TRUE(isDumpTypeSupported("FaultLog", subTreePaths));
}

TEST(LogServicesDumpClearTest, DumpTypeUnsupportedWhenPathAbsent)
{
    dbus::utility::MapperGetSubTreePathsResponse subTreePaths = {
        "/xyz/openbmc_project/dump/bmc", "/xyz/openbmc_project/dump/system"};
    EXPECT_FALSE(isDumpTypeSupported("FaultLog", subTreePaths));
    EXPECT_FALSE(isDumpTypeSupported("FaultLog", {}));
}

dbus::utility::ManagedObjectType makeCompletedSystemDump()
{
    dbus::utility::DBusInterfacesMap interfaces;
    interfaces.emplace_back(
        "xyz.openbmc_project.Common.Progress",
        dbus::utility::DBusPropertiesMap{
            {"Status",
             std::string(
                 "xyz.openbmc_project.Common.Progress.OperationStatus.Completed")}});
    interfaces.emplace_back(
        "xyz.openbmc_project.Dump.Entry",
        dbus::utility::DBusPropertiesMap{{"Size", uint64_t{1024}}});

    dbus::utility::ManagedObjectType managed;
    managed.emplace_back(
        sdbusplus::object_path("/xyz/openbmc_project/dump/system/entry/1"),
        std::move(interfaces));
    return managed;
}

TEST(SystemDumpEntryTest, EntryHasMessageAndSeverity)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    dump_utils::afterGetManagedObjectsDumpEntryById(
        asyncResp, "1", "System", dump_utils::getDumpEntriesPath("System"),
        boost::system::error_code{}, makeCompletedSystemDump());

    const nlohmann::json& entry = asyncResp->res.jsonValue;
    EXPECT_EQ(entry["Id"], "1");
    EXPECT_EQ(entry["OEMDiagnosticDataType"], "System");
    EXPECT_EQ(entry["Message"], "");
    EXPECT_EQ(entry["Severity"], "OK");
}

TEST(SystemDumpEntryTest, CollectionMembersHaveMessageAndSeverity)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    dump_utils::afterGetManagedObjectsDumpEntryCollection(
        asyncResp, dump_utils::getDumpEntriesPath("System"), "System",
        boost::system::error_code{}, makeCompletedSystemDump());

    const nlohmann::json& members = asyncResp->res.jsonValue["Members"];
    ASSERT_EQ(members.size(), 1U);
    EXPECT_EQ(members[0]["Message"], "");
    EXPECT_EQ(members[0]["Severity"], "OK");
}

} // namespace
} // namespace redfish
