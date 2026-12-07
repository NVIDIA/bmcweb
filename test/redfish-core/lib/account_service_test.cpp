#include "async_resp.hpp"
#include "error_messages.hpp"
#include "http_response.hpp"
#include "nvidia_account_service.hpp"

#include <security/_pam_types.h>

#include <boost/beast/http/status.hpp>
#include <boost/system/errc.hpp>
#include <boost/system/error_code.hpp>
#include <nlohmann/json.hpp>

#include <memory>
#include <string>

#include <gtest/gtest.h>

namespace redfish
{
namespace
{

using json = nlohmann::json;

TEST(PropertyValueError, DoesNotExposeWriteOnlyPassword)
{
    crow::Response res;

    messages::propertyValueError(res, "Password");

    EXPECT_EQ(res.result(), boost::beast::http::status::bad_request);
    const json& message = res.jsonValue["Password@Message.ExtendedInfo"][0];
    EXPECT_EQ(message["MessageId"], "Base.1.21.PropertyValueError");
    EXPECT_EQ(message["Message"],
              "The value provided for the property Password is not valid.");
    EXPECT_EQ(message["MessageArgs"], json::array({"Password"}));
    EXPECT_EQ(res.jsonValue.dump().find("null"), std::string::npos);
}

TEST(PasswordRejectedError, ShortPasswordReportsIncorrectLength)
{
    crow::Response res;

    passwordRejectedError(res, 14, 15);

    EXPECT_EQ(res.result(), boost::beast::http::status::bad_request);
    EXPECT_EQ(res.jsonValue["error"]["@Message.ExtendedInfo"][0]["MessageId"],
              "Base.1.21.PasswordIncorrectLength");
}

TEST(PasswordRejectedError, ValidLengthReportsComplexityNotMet)
{
    crow::Response res;

    passwordRejectedError(res, 15, 15);

    EXPECT_EQ(res.result(), boost::beast::http::status::bad_request);
    EXPECT_EQ(res.jsonValue["error"]["@Message.ExtendedInfo"][0]["MessageId"],
              "Base.1.21.PasswordComplexityNotMet");
}

TEST(AfterDeleteUserOnPasswordFailure, DeleteFailureReportsInternalError)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();

    afterDeleteUserOnPasswordFailure(
        asyncResp, PAM_AUTHTOK_ERR, 14,
        boost::system::errc::make_error_code(boost::system::errc::io_error));

    EXPECT_EQ(asyncResp->res.result(),
              boost::beast::http::status::internal_server_error);
}

TEST(AfterDeleteUserOnPasswordFailure, NonPolicyFailureReportsInternalError)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();

    afterDeleteUserOnPasswordFailure(asyncResp, PAM_SYSTEM_ERR, 15,
                                     boost::system::error_code());

    EXPECT_EQ(asyncResp->res.result(),
              boost::beast::http::status::internal_server_error);
}

} // namespace
} // namespace redfish
