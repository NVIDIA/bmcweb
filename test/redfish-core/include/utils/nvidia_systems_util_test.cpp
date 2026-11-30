#include "bmcweb_config.h"

#include "app.hpp"
#include "async_resp.hpp"
#include "http_request.hpp"
#include "http_response.hpp"
#include "sessions.hpp"
#include "systems.hpp"
#include "utils/nvidia_systems_util.hpp"

#include <boost/beast/http/status.hpp>
#include <boost/beast/http/verb.hpp>
#include <nlohmann/json.hpp>

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>

#include <gtest/gtest.h>

namespace redfish
{
namespace
{

using boost::beast::http::status;

crow::Request systemPatchRequest(std::string_view body, const std::string& role)
{
    std::error_code ec;
    crow::Request req(
        crow::Request::Body{
            boost::beast::http::verb::patch,
            "/redfish/v1/Systems/" +
                std::string(BMCWEB_REDFISH_SYSTEM_URI_NAME) + "/",
            11, std::string(body)},
        ec);
    req.addHeader("Content-Type", "application/json");
    if (!role.empty())
    {
        auto session = std::make_shared<persistent_data::UserSession>();
        session->username = "user";
        session->userRole = role;
        req.session = session;
    }
    return req;
}

bool isInsufficientPrivilege(const crow::Response& res)
{
    const nlohmann::json& body = res.jsonValue;
    auto error = body.find("error");
    if (error == body.end())
    {
        return false;
    }
    auto info = error->find("@Message.ExtendedInfo");
    if (info == error->end() || !info->is_array() || info->empty())
    {
        return false;
    }
    auto id = info->front().find("MessageId");
    if (id == info->front().end() || !id->is_string())
    {
        return false;
    }
    return id->get_ref<const std::string&>().ends_with(
        ".InsufficientPrivilege");
}

TEST(NvidiaServicePatchCheck, AllowsAndRejectsByRole)
{
    struct Case
    {
        std::string role;
        bool requested;
        bool allowed;
    };
    for (const Case& c :
         {Case{"priv-admin", true, true}, Case{"priv-operator", true, false},
          Case{"priv-user", true, false}, Case{"", true, true},
          Case{"priv-operator", false, true}})
    {
        auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
        std::optional<bool> ssh;
        if (c.requested)
        {
            ssh = false;
        }
        EXPECT_EQ(nvidia_systems_utils::isServicePatchAllowed(
                      systemPatchRequest("{}", c.role), asyncResp, ssh,
                      std::nullopt),
                  c.allowed)
            << c.role << " " << c.requested;
        EXPECT_EQ(asyncResp->res.result(),
                  c.allowed ? status::ok : status::forbidden)
            << c.role;
        EXPECT_EQ(isInsufficientPrivilege(asyncResp->res), !c.allowed)
            << c.role;
    }
}

TEST(NvidiaServicePatchCheck, OperatorCannotToggleServices)
{
    for (
        std::string_view body :
        {R"({"SerialConsole":{"SSH":{"ServiceEnabled":false}}})",
         R"({"SerialConsole":{"SSH":{"ServiceEnabled":true}}})",
         R"({"IPMIHostInterface":{"ServiceEnabled":false}})",
         R"({"AssetTag":"x","SerialConsole":{"SSH":{"ServiceEnabled":false}}})"})
    {
        App app;
        crow::Request req = systemPatchRequest(body, "priv-operator");
        auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
        handleComputerSystemPatch(app, req, asyncResp,
                                  std::string(BMCWEB_REDFISH_SYSTEM_URI_NAME));
        EXPECT_EQ(asyncResp->res.result(), status::forbidden) << body;
        EXPECT_TRUE(isInsufficientPrivilege(asyncResp->res)) << body;
    }
}

} // namespace
} // namespace redfish
