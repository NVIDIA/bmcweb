#pragma once

#include "app.hpp"
#include "async_resp.hpp"
#include "boost_formatters.hpp"
#include "certificate_service.hpp"
#include "dbus_utility.hpp"
#include "error_messages.hpp"
#include "generated/enums/account_service.hpp"
#include "http_response.hpp"
#include "logging.hpp"
#include "nvidia_error_messages.hpp"
#include "persistent_data.hpp"
#include "query.hpp"
#include "registries/privilege_registry.hpp"
#include "sessions.hpp"
#include "utils/collection.hpp"
#include "utils/dbus_utils.hpp"
#include "utils/json_utils.hpp"

#include <security/_pam_types.h>

#include <boost/system/error_code.hpp>
#include <boost/url/format.hpp>
#include <boost/url/url.hpp>
#include <sdbusplus/asio/property.hpp>
#include <sdbusplus/unpack_properties.hpp>
#include <utils/privilege_utils.hpp>
#include <utils/registry_utils.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
namespace redfish
{

inline void handleNvidiaResolution(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::optional<std::string>& password)
{
    if (!password)
    {
        messages::internalError(asyncResp->res);
        return;
    }
    redfish::message_registries::updateResolution(asyncResp, *password,
                                                  "resolution");
}

inline void handleNvidiaDeleteError(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& username, sdbusplus::message::message& m)
{
    const sd_bus_error* dbusError = m.get_error();
    if ((dbusError != nullptr) && (dbusError->name != nullptr))
    {
        if (strcmp(dbusError->name,
                   "xyz.openbmc_project.Common.Error.NotAllowed") == 0)
        {
            messages::resourceCannotBeDeleted(
                asyncResp->res, "#ManagerAccount.v1_4_0.ManagerAccount",
                username);
        }
        else if (strcmp(dbusError->name,
                        "org.freedesktop.DBus.Error.UnknownObject") == 0)
        {
            messages::resourceNotFound(asyncResp->res,
                                       "#ManagerAccount.v1_4_0.ManagerAccount",
                                       username);
        }
        else
        {
            messages::internalError(asyncResp->res);
        }
    }
    else
    {
        messages::internalError(asyncResp->res);
    }
}
inline void handleNvidiaBootstrapSelfDelete(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& username)
{
    sdbusplus::message::object_path userObjPath("/xyz/openbmc_project/user/");
    userObjPath /= username;
    const std::string userPath(userObjPath);

    privilege_utils::isBiosPrivilege(
        username,
        [asyncResp, username,
         userPath](const boost::system::error_code& ec, const bool isBios) {
            if (ec || !isBios)
            {
                messages::operationNotAllowed(asyncResp->res);
                return;
            }
            dbus::utility::async_method_call(
                asyncResp,
                [asyncResp, username](const boost::system::error_code& ec2,
                                      sdbusplus::message::message& m) {
                    if (ec2)
                    {
                        handleNvidiaDeleteError(asyncResp, username, m);
                        return;
                    }
                    messages::accountRemoved(asyncResp->res);
                },
                "xyz.openbmc_project.User.Manager", userPath,
                "xyz.openbmc_project.Object.Delete", "Delete");
        });
}

inline void passwordRejectedError(crow::Response& res, size_t length,
                                  uint8_t minLength)
{
    if (length < minLength)
    {
        messages::passwordIncorrectLength(res);
        return;
    }
    messages::passwordComplexityNotMet(res);
}

inline void handlePasswordRejected(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp, size_t length)
{
    dbus::utility::getProperty<uint8_t>(
        "xyz.openbmc_project.User.Manager", "/xyz/openbmc_project/user",
        "xyz.openbmc_project.User.AccountPolicy", "MinPasswordLength",
        [asyncResp,
         length](const boost::system::error_code& ec, uint8_t minLength) {
            if (ec)
            {
                BMCWEB_LOG_ERROR("D-Bus response error {}", ec);
                messages::propertyValueError(asyncResp->res, "Password");
                return;
            }
            passwordRejectedError(asyncResp->res, length, minLength);
        });
}

inline void afterDeleteUserOnPasswordFailure(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp, int retval,
    size_t length, const boost::system::error_code& ec)
{
    if (ec)
    {
        messages::internalError(asyncResp->res);
        return;
    }
    if (retval == PAM_AUTHTOK_ERR || retval == PAM_NEW_AUTHTOK_REQD ||
        retval == PAM_CONV_ERR)
    {
        handlePasswordRejected(asyncResp, length);
        return;
    }
    messages::internalError(asyncResp->res);
}

} // namespace redfish
