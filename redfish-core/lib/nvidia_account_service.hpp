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

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <variant>
#include <vector>
namespace redfish
{

inline bool isUserPrivilege(const dbus::utility::DBusInterfacesMap& interfaces,
                            const std::string& privilege)
{
    for (const auto& [iface, props] : interfaces)
    {
        if (iface != "xyz.openbmc_project.User.Attributes")
        {
            continue;
        }
        auto it = std::ranges::find_if(props, [](const auto& p) {
            return p.first == "UserPrivilege";
        });
        if (it == props.end())
        {
            return false;
        }
        const auto* priv = std::get_if<std::string>(&it->second);
        return priv != nullptr && *priv == privilege;
    }
    return false;
}

inline bool addServiceAccountTypes(
    std::string_view userGroup,
    [[maybe_unused]] std::vector<std::string>& accountTypes)
{
    // The 'service' group marks the built-in service account. The group is
    // valid but contributes no AccountTypes: the account holds the NoAccess
    // role and every Redfish resource is denied to it (HTTP 403), so it must
    // not advertise 'Redfish' ("allowed to access Redfish services") or
    // 'WebUI', which bmcweb only ever grants together with 'Redfish' (see
    // translateUserGroup / getUserGroupFromAccountType). Its console access
    // is reported through the 'ssh' and 'hostconsole' groups.
    return userGroup == "service";
}

constexpr std::string_view serviceAccountName = "service";

// The built-in 'service' account only allows its password to be changed.
// Returns false (and fills the response) if the request contains any known
// property other than Password. Unknown properties are left to the caller,
// which reports them as PropertyUnknown, as for any other account. The caller
// parses the body before it rejects the request, so both kinds of error are
// reported.
inline bool validateServiceAccountPatch(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    std::string_view username, const nlohmann::json::object_t& jsonRequest)
{
    if (username != serviceAccountName)
    {
        return true;
    }
    // Writable on other accounts, read-only on the service account
    constexpr std::array<std::string_view, 6> readOnlyProperties = {
        "AccountTypes",       "Enabled", "Locked",
        "PasswordExpiration", "RoleId",  "UserName"};
    bool valid = true;
    for (const auto& [property, value] : jsonRequest)
    {
        if (std::ranges::find(readOnlyProperties, property) ==
            readOnlyProperties.end())
        {
            continue;
        }
        messages::propertyNotWritable(asyncResp->res, property);
        valid = false;
    }
    if (!valid)
    {
        asyncResp->res.result(boost::beast::http::status::bad_request);
    }
    return valid;
}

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
    sdbusplus::object_path userObjPath("/xyz/openbmc_project/user/");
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
