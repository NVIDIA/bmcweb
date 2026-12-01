// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES.
#pragma once

#include "bmcweb_config.h"

#include "app.hpp"
#include "async_resp.hpp"
#include "dbus_utility.hpp"
#include "error_messages.hpp"
#include "http_request.hpp"
#include "logging.hpp"
#include "query.hpp"
#include "registries/privilege_registry.hpp"
#include "utils/dbus_utils.hpp"

#include <systemd/sd-bus.h>

#include <boost/beast/http/verb.hpp>
#include <boost/system/error_code.hpp>
#include <sdbusplus/message.hpp>

#include <algorithm>
#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace redfish::nvidia::stel
{
constexpr const char* deleteAllInterface =
    "xyz.openbmc_project.Collection.DeleteAll";
constexpr std::string_view stelHistoryInterface = "com.nvidia.STEL";

struct STELHistoryClearTarget
{
    std::string service;
    std::string path;
};

inline std::optional<STELHistoryClearTarget> findSTELHistoryClearTarget(
    const dbus::utility::MapperGetSubTreeResponse& subtree)
{
    std::optional<STELHistoryClearTarget> target;
    for (const auto& [path, services] : subtree)
    {
        for (const auto& [service, interfaces] : services)
        {
            if (std::ranges::find(interfaces, stelHistoryInterface) ==
                    interfaces.end() ||
                std::ranges::find(interfaces, deleteAllInterface) ==
                    interfaces.end())
            {
                continue;
            }
            if (target)
            {
                return std::nullopt;
            }
            target.emplace(STELHistoryClearTarget{service, path});
        }
    }
    return target;
}

inline void getSTELHistoryClearProviders(
    std::function<void(const boost::system::error_code&,
                       const dbus::utility::MapperGetSubTreeResponse&)>&&
        callback)
{
    constexpr std::array<std::string_view, 2> interfaces = {
        stelHistoryInterface, deleteAllInterface};
    dbus::utility::getSubTree("/xyz/openbmc_project/stel", 0, interfaces,
                              std::move(callback));
}

inline void handleSTELHistoryClearError(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const sd_bus_error* error)
{
    const std::string_view name =
        error != nullptr && error->name != nullptr ? error->name : "";
    if (name == "xyz.openbmc_project.Common.Error.Unavailable")
    {
        messages::resourceInUse(asyncResp->res);
        return;
    }
    if (name == SD_BUS_ERROR_UNKNOWN_OBJECT ||
        name == SD_BUS_ERROR_UNKNOWN_INTERFACE ||
        name == SD_BUS_ERROR_UNKNOWN_METHOD ||
        name == SD_BUS_ERROR_SERVICE_UNKNOWN ||
        name == SD_BUS_ERROR_NAME_HAS_NO_OWNER)
    {
        messages::resourceNotFound(asyncResp->res, "LogService", "STEL");
        return;
    }
    messages::internalError(asyncResp->res);
}

inline void issueSTELHistoryDeleteAll(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const STELHistoryClearTarget& target)
{
    dbus::utility::async_method_call(
        asyncResp,
        [asyncResp](const boost::system::error_code& ec,
                    const sdbusplus::message_t& msg) {
            if (ec)
            {
                BMCWEB_LOG_ERROR("STEL history clear failed: {}", ec);
                handleSTELHistoryClearError(asyncResp, msg.get_error());
                return;
            }
            messages::success(asyncResp->res);
        },
        target.service, target.path, deleteAllInterface, "DeleteAll");
}

inline void handleSTELHistoryClearSupport(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const boost::system::error_code& ec,
    const dbus::utility::MapperGetSubTreeResponse& subtree)
{
    if (ec && !isObjectMapperNotFound(ec))
    {
        BMCWEB_LOG_ERROR("STEL clear capability lookup failed: {}", ec);
        messages::internalError(asyncResp->res);
        return;
    }
    const auto target = findSTELHistoryClearTarget(subtree);
    if (ec || !target)
    {
        messages::resourceNotFound(asyncResp->res, "LogService", "STEL");
        return;
    }
    issueSTELHistoryDeleteAll(asyncResp, *target);
}

inline void handleSTELHistoryClearAction(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& dumpPath, const boost::system::error_code& ec,
    const dbus::utility::MapperGetSubTreeResponse& subtree)
{
    if (!ec && findSTELHistoryClearTarget(subtree))
    {
        asyncResp->res
            .jsonValue["Actions"]["Oem"]["#NvidiaLogService.ClearSTELHistory"]
                      ["target"] =
            dumpPath + "/Actions/Oem/NvidiaLogService.ClearSTELHistory";
    }
}

inline void addClearHistoryAction(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& dumpType, const std::string& dumpPath)
{
    if (dumpType == "System")
    {
        getSTELHistoryClearProviders(
            std::bind_front(handleSTELHistoryClearAction, asyncResp, dumpPath));
    }
}

inline void handleLogServicesDumpClearSTELHistoryPost(
    crow::App& app, const crow::Request& req,
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& systemName)
{
    if (!redfish::setUpRedfishRoute(app, req, asyncResp))
    {
        return;
    }
    if (BMCWEB_EXPERIMENTAL_REDFISH_MULTI_COMPUTER_SYSTEM ||
        systemName != BMCWEB_REDFISH_SYSTEM_URI_NAME)
    {
        messages::resourceNotFound(asyncResp->res, "ComputerSystem",
                                   systemName);
        return;
    }
    getSTELHistoryClearProviders(
        std::bind_front(handleSTELHistoryClearSupport, asyncResp));
}

inline void requestRoutesClearHistory(App& app)
{
    BMCWEB_ROUTE(
        app,
        "/redfish/v1/Systems/<str>/LogServices/Dump/Actions/Oem/NvidiaLogService.ClearSTELHistory/")
        .privileges(redfish::privileges::postLogService)
        .methods(boost::beast::http::verb::post)(std::bind_front(
            handleLogServicesDumpClearSTELHistoryPost, std::ref(app)));
}
} // namespace redfish::nvidia::stel
