// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright OpenBMC Authors
#include "app.hpp"
#include "async_resp.hpp"
#include "dbus_utility.hpp"
#include "http_request.hpp"
#include "log_services.hpp"
#include "nvidia_log_services_stel.hpp"
#include "sessions.hpp"
#include "utils/nvidia_dump_utils.hpp"

#include <boost/beast/http/field.hpp>
#include <boost/beast/http/status.hpp>
#include <boost/beast/http/verb.hpp>
#include <boost/system/errc.hpp>
#include <boost/system/error_code.hpp>

#include <memory>
#include <system_error>

#include <gtest/gtest.h>

namespace redfish
{
namespace
{

TEST(LogServicesDumpServiceTest, LogServicesInvalidDumpServiceGetReturnsError)
{
    auto shareAsyncResp = std::make_shared<bmcweb::AsyncResp>();
    getDumpServiceInfo(shareAsyncResp, "Invalid");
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

TEST(LogServicesSTELHistoryClearTest, RequiresBothInterfacesOnTheSameProvider)
{
    const char* path = "/xyz/openbmc_project/stel/test_collector";
    const char* service = "com.nvidia.STEL.TestProvider";
    dbus::utility::MapperGetSubTreeResponse subtree = {
        {path,
         {{service, {std::string(nvidia::stel::stelHistoryInterface)}},
          {nvidia_dump_utils::dumpManagerService,
           {nvidia::stel::deleteAllInterface}}}},
        {"/xyz/openbmc_project/stel/unrelated",
         {{service, {nvidia::stel::deleteAllInterface}}}}};
    EXPECT_FALSE(nvidia::stel::findSTELHistoryClearTarget(subtree));

    subtree.front().second.front().second.emplace_back(
        nvidia::stel::deleteAllInterface);
    const auto target = nvidia::stel::findSTELHistoryClearTarget(subtree);
    if (!target)
    {
        FAIL() << "Expected a provider with both STEL interfaces";
    }
    EXPECT_EQ(target->service, service);
    EXPECT_EQ(target->path, path);
}

TEST(LogServicesSTELHistoryClearTest, RejectsAmbiguousProviders)
{
    const dbus::utility::MapperGetSubTreeResponse subtree = {
        {"/xyz/openbmc_project/stel/first",
         {{"com.nvidia.STEL.First",
           {std::string(nvidia::stel::stelHistoryInterface),
            nvidia::stel::deleteAllInterface}}}},
        {"/xyz/openbmc_project/stel/second",
         {{"com.nvidia.STEL.Second",
           {std::string(nvidia::stel::stelHistoryInterface),
            nvidia::stel::deleteAllInterface}}}}};
    EXPECT_FALSE(nvidia::stel::findSTELHistoryClearTarget(subtree));
}

TEST(LogServicesSTELHistoryClearTest, MissingCapabilityReturnsResourceNotFound)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    nvidia::stel::handleSTELHistoryClearSupport(asyncResp, {}, {});
    EXPECT_EQ(asyncResp->res.result(), boost::beast::http::status::not_found);

    asyncResp = std::make_shared<bmcweb::AsyncResp>();
    nvidia::stel::handleSTELHistoryClearSupport(
        asyncResp, {EBADR, boost::system::generic_category()}, {});
    EXPECT_EQ(asyncResp->res.result(), boost::beast::http::status::not_found);
}

TEST(LogServicesSTELHistoryClearTest, MapperErrorReturnsInternalError)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    auto ec =
        boost::system::errc::make_error_code(boost::system::errc::io_error);
    nvidia::stel::handleSTELHistoryClearSupport(asyncResp, ec, {});
    EXPECT_EQ(asyncResp->res.result(),
              boost::beast::http::status::internal_server_error);
}

TEST(LogServicesSTELHistoryClearTest, HandlesBackendDisappearanceAndBusy)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    const sd_bus_error missing{.name = SD_BUS_ERROR_UNKNOWN_METHOD,
                               .message = "Unavailable",
                               ._need_free = 0};
    nvidia::stel::handleSTELHistoryClearError(asyncResp, &missing);
    EXPECT_EQ(asyncResp->res.result(), boost::beast::http::status::not_found);

    asyncResp = std::make_shared<bmcweb::AsyncResp>();
    const sd_bus_error busy{
        .name = "xyz.openbmc_project.Common.Error.Unavailable",
        .message = "Busy",
        ._need_free = 0};
    nvidia::stel::handleSTELHistoryClearError(asyncResp, &busy);
    EXPECT_EQ(asyncResp->res.result(),
              boost::beast::http::status::service_unavailable);
}

boost::beast::http::status dispatchSTELHistoryClear(
    App& app, boost::beast::http::verb method, const char* role)
{
    std::error_code ec;
    auto request = std::make_shared<crow::Request>("{}", ec);
    request->method(method);
    // Use an invalid system so an authorised request stops before D-Bus.
    EXPECT_TRUE(request->target(
        "/redfish/v1/Systems/no-such-system/LogServices/Dump/Actions/Oem/NvidiaLogService.ClearSTELHistory"));
    request->session = std::make_shared<persistent_data::UserSession>();
    request->session->userRole = role;
    request->sessionPrivilegesResolved = true;
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    app.handle(request, asyncResp);
    EXPECT_EQ(asyncResp->res.getHeaderValue(boost::beast::http::field::allow),
              "POST");
    return asyncResp->res.result();
}

TEST(LogServicesSTELHistoryClearTest, SlashlessPostRequiresConfigureManager)
{
    namespace http = boost::beast::http;
    App app;
    requestRoutesSystemDumpClear(app);
    app.validate();

    EXPECT_EQ(dispatchSTELHistoryClear(app, http::verb::get, "priv-admin"),
              http::status::method_not_allowed);
    EXPECT_EQ(dispatchSTELHistoryClear(app, http::verb::post, "priv-user"),
              http::status::forbidden);
    EXPECT_EQ(dispatchSTELHistoryClear(app, http::verb::post, "priv-operator"),
              http::status::forbidden);
    EXPECT_EQ(dispatchSTELHistoryClear(app, http::verb::post, "priv-admin"),
              http::status::not_found);
}

} // namespace
} // namespace redfish
