#include "error_messages.hpp"
#include "http_response.hpp"

#include <boost/beast/http/status.hpp>
#include <nlohmann/json.hpp>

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
    EXPECT_EQ(message["MessageId"], "Base.1.19.PropertyValueError");
    EXPECT_EQ(message["Message"],
              "The value provided for the property Password is not valid.");
    EXPECT_EQ(message["MessageArgs"], json::array({"Password"}));
    EXPECT_EQ(res.jsonValue.dump().find("null"), std::string::npos);
}

} // namespace
} // namespace redfish
