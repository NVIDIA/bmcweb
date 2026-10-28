#include "async_resp.hpp"
#include "dbus_utility.hpp"
#include "http_request.hpp"
#include "http_response.hpp"
#include "nvidia_error_messages.hpp"
#include "utils/environment_util.hpp"
#include "utils/nvidia_async_set_callbacks.hpp"
#include "utils/nvidia_async_set_utils.hpp"
#include "utils/nvidia_processor_utils.hpp"

#include <asm-generic/errno.h>

#include <boost/beast/http/field.hpp>
#include <boost/beast/http/status.hpp>
#include <boost/system/errc.hpp>
#include <boost/system/error_code.hpp>
#include <nlohmann/json.hpp>

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>

#include <gtest/gtest.h>

namespace redfish::nvidia_processor_utils
{
namespace
{

std::string renderMask(uint64_t enableMask, uint64_t supportedMask)
{
    return formatPCIeLinkEnableMask(
        enableMask, pcieLinkEnableMaskHexDigits(enableMask, supportedMask));
}

std::string renderSupported(uint64_t enableMask, uint64_t supportedMask)
{
    return formatPCIeLinkEnableMask(
        supportedMask, pcieLinkEnableMaskHexDigits(enableMask, supportedMask));
}

TEST(PCIeLinkEnableMask, widthFollowsSupportedMask)
{
    // 48 root ports: both members render at the device-reported width so a
    // client can compare them digit for digit.
    EXPECT_EQ(renderMask(0x0, 0xFFFFFFFFFFFF), "0x000000000000");
    EXPECT_EQ(renderSupported(0x0, 0xFFFFFFFFFFFF), "0xFFFFFFFFFFFF");
    EXPECT_EQ(renderMask(0x100000001001, 0xFFFFFFFFFFFF), "0x100000001001");
}

TEST(PCIeLinkEnableMask, narrowerDeviceMask)
{
    // A device reporting only 8 root ports renders two digits, not twelve.
    EXPECT_EQ(renderMask(0x3, 0xFF), "0x03");
    EXPECT_EQ(renderSupported(0x3, 0xFF), "0xFF");
}

TEST(PCIeLinkEnableMask, zeroMaskStillRendersOneDigit)
{
    // bit_width(0) is 0; the width floor keeps intToHexString from
    // underflowing its digit index.
    EXPECT_EQ(renderMask(0x0, 0x0), "0x0");
    EXPECT_EQ(renderSupported(0x0, 0x0), "0x0");
}

TEST(PCIeLinkEnableMask, strayHighBitsAreNotTruncated)
{
    // intToHexString truncates to the digits requested, so a backend value
    // wider than SupportedMask must widen both members rather than lose bits.
    EXPECT_EQ(renderMask(0xABC, 0xF), "0xABC");
    EXPECT_EQ(renderSupported(0xABC, 0xF), "0x00F");
}

TEST(PCIeLinkEnableMask, writableOnlyDuringTheWindow)
{
    constexpr const char* prefix =
        "xyz.openbmc_project.State.Decorator.OperationalStatus.StateType.";
    EXPECT_TRUE(isPCIeLinkEnableMaskWritable(std::string(prefix) + "Enabled"));
    // ENABLED_UPDATEPENDING: a set is in flight but the window is still open.
    EXPECT_TRUE(
        isPCIeLinkEnableMaskWritable(std::string(prefix) + "Deferring"));

    EXPECT_FALSE(
        isPCIeLinkEnableMaskWritable(std::string(prefix) + "Starting"));
    EXPECT_FALSE(
        isPCIeLinkEnableMaskWritable(std::string(prefix) + "Disabled"));
    EXPECT_FALSE(isPCIeLinkEnableMaskWritable(
        std::string(prefix) + "UnavailableOffline"));
    EXPECT_FALSE(isPCIeLinkEnableMaskWritable(std::string(prefix) + "None"));
    EXPECT_FALSE(isPCIeLinkEnableMaskWritable(""));
}

TEST(PCIeLinkEnableMask, windowClosedResponseTellsTheOperatorWhatToDo)
{
    // A PATCH refused because the window is shut is the outcome an operator
    // hits most, and the value they sent was fine. Pin the whole payload:
    // the 503 and Retry-After are what a client retries on, and the
    // resolution is the only place the window is explained.
    crow::Response res;
    messages::serviceTemporarilyUnavailableMsg(
        res, pcieLinkEnableMaskRetryAfter,
        pcieLinkEnableMaskWindowClosedResolution);

    EXPECT_EQ(res.result(), boost::beast::http::status::service_unavailable);
    EXPECT_EQ(res.getHeaderValue(boost::beast::http::field::retry_after), "60");

    const nlohmann::json& err = res.jsonValue["error"];
    EXPECT_EQ(err["code"], "Base.1.19.ServiceTemporarilyUnavailable");
    const nlohmann::json& info = err["@Message.ExtendedInfo"][0];
    EXPECT_EQ(info["MessageId"], "Base.1.19.ServiceTemporarilyUnavailable");
    EXPECT_EQ(info["Message"],
              "The service is temporarily unavailable.  Retry in 60 seconds.");
    EXPECT_EQ(info["MessageArgs"], nlohmann::json::array({"60"}));
    EXPECT_EQ(info["MessageSeverity"], "Critical");
    EXPECT_EQ(info["Resolution"], pcieLinkEnableMaskWindowClosedResolution);
}

TEST(PCIeLinkEnableMask, unavailableResponseSeparatesTerminusLossFromTheWindow)
{
    // Same 503 and same Retry-After, different cause: the resolution must
    // not tell the operator to wait for a window when the effecter simply
    // did not answer.
    crow::Response res;
    messages::serviceTemporarilyUnavailableMsg(
        res, pcieLinkEnableMaskRetryAfter,
        pcieLinkEnableMaskUnavailableResolution);

    EXPECT_EQ(res.result(), boost::beast::http::status::service_unavailable);
    EXPECT_EQ(res.getHeaderValue(boost::beast::http::field::retry_after), "60");
    EXPECT_EQ(res.jsonValue["error"]["@Message.ExtendedInfo"][0]["Resolution"],
              pcieLinkEnableMaskUnavailableResolution);
}

crow::Request patchRequest(std::string_view body)
{
    std::error_code ec;
    crow::Request request(std::string(body), ec);
    request.addHeader(boost::beast::http::field::content_type,
                      "application/json");
    return request;
}

std::string basePowerWattsBody(std::string_view members)
{
    return std::string(R"({"Oem":{"Nvidia":{"GPUBasePowerWatts":{)") +
           std::string(members) + "}}}}";
}

TEST(EnvironmentMetricsPatch, readsAllMembersInOnePass)
{
    crow::Response res;
    crow::Request req = patchRequest(
        R"({"PowerLimitWatts":{"SetPoint":1800},"Oem":{"Nvidia":{)"
        R"("PowerLimitPersistency":true,)"
        R"("EDPpPercent":{"SetPoint":90,"Persistency":false},)"
        R"("GPUBasePowerWatts":{"SetPoint":1500,"Persistency":true}}}})");
    EnvironmentMetricsPatch patch;

    EXPECT_TRUE(readEnvironmentMetricsPatch(req, res, patch));
    EXPECT_EQ(res.result(), boost::beast::http::status::ok);
    EXPECT_EQ(patch.powerLimitSetPoint, 1800);
    EXPECT_EQ(patch.powerLimitPersistency, true);
    EXPECT_EQ(patch.edppSetPoint, 90U);
    EXPECT_EQ(patch.edppPersistency, false);
    EXPECT_EQ(patch.basePowerWattsSetPoint, 1500U);
    EXPECT_EQ(patch.basePowerWattsPersistency, true);
}

TEST(EnvironmentMetricsPatch, absentMembersStayEmpty)
{
    crow::Response res;
    crow::Request req =
        patchRequest(R"({"PowerLimitWatts":{"SetPoint":1800}})");
    EnvironmentMetricsPatch patch;

    EXPECT_TRUE(readEnvironmentMetricsPatch(req, res, patch));
    EXPECT_EQ(patch.powerLimitSetPoint, 1800);
    EXPECT_FALSE(patch.edppSetPoint.has_value());
    EXPECT_FALSE(patch.basePowerWattsSetPoint.has_value());
    EXPECT_FALSE(patch.basePowerWattsPersistency.has_value());
}

TEST(EnvironmentMetricsPatch, edppWithoutBasePowerWattsIsAccepted)
{
    crow::Response res;
    crow::Request req =
        patchRequest(R"({"Oem":{"Nvidia":{"EDPpPercent":{"SetPoint":85}}}})");
    EnvironmentMetricsPatch patch;

    EXPECT_TRUE(readEnvironmentMetricsPatch(req, res, patch));
    EXPECT_EQ(patch.edppSetPoint, 85U);
    EXPECT_FALSE(patch.edppPersistency.has_value());
    EXPECT_FALSE(patch.basePowerWattsSetPoint.has_value());
}

TEST(EnvironmentMetricsPatch, badPowerLimitRejectsTheWholeRequest)
{
    crow::Response res;
    crow::Request req = patchRequest(
        R"({"PowerLimitWatts":{"SetPoint":"high"},"Oem":{"Nvidia":{)"
        R"("GPUBasePowerWatts":{"SetPoint":1500}}}})");
    EnvironmentMetricsPatch patch;

    EXPECT_FALSE(readEnvironmentMetricsPatch(req, res, patch));
    EXPECT_EQ(res.result(), boost::beast::http::status::bad_request);
    EXPECT_EQ(res.jsonValue["SetPoint@Message.ExtendedInfo"][0]["MessageId"],
              "Base.1.19.PropertyValueTypeError");
}

TEST(EnvironmentMetricsPatch, emptyPowerLimitChangesNothing)
{
    crow::Response res;
    crow::Request req = patchRequest(R"({"PowerLimitWatts":{}})");
    EnvironmentMetricsPatch patch;

    EXPECT_TRUE(readEnvironmentMetricsPatch(req, res, patch));
    EXPECT_FALSE(patch.powerLimitSetPoint.has_value());
}

TEST(BasePowerWattsPatch, acceptsSetPointWithPersistency)
{
    crow::Response res;
    crow::Request req = patchRequest(
        basePowerWattsBody(R"("SetPoint":1500,"Persistency":true)"));
    EnvironmentMetricsPatch patch;

    EXPECT_TRUE(readEnvironmentMetricsPatch(req, res, patch));
    EXPECT_EQ(patch.basePowerWattsSetPoint, 1500U);
    EXPECT_EQ(patch.basePowerWattsPersistency, true);
    EXPECT_EQ(res.result(), boost::beast::http::status::ok);
}

TEST(BasePowerWattsPatch, persistencyIsOptional)
{
    crow::Response res;
    crow::Request req = patchRequest(basePowerWattsBody(R"("SetPoint":1500)"));
    EnvironmentMetricsPatch patch;

    EXPECT_TRUE(readEnvironmentMetricsPatch(req, res, patch));
    EXPECT_EQ(patch.basePowerWattsSetPoint, 1500U);
    EXPECT_FALSE(patch.basePowerWattsPersistency.has_value());
}

TEST(BasePowerWattsPatch, emptyObjectChangesNothing)
{
    crow::Response res;
    crow::Request req = patchRequest(basePowerWattsBody(""));
    EnvironmentMetricsPatch patch;

    EXPECT_TRUE(readEnvironmentMetricsPatch(req, res, patch));
    EXPECT_FALSE(patch.basePowerWattsSetPoint.has_value());
    EXPECT_FALSE(patch.basePowerWattsPersistency.has_value());
    EXPECT_EQ(res.result(), boost::beast::http::status::ok);
}

TEST(BasePowerWattsPatch, persistencyOnlyReportsMissingSetPoint)
{
    crow::Response res;
    crow::Request req =
        patchRequest(basePowerWattsBody(R"("Persistency":true)"));
    EnvironmentMetricsPatch patch;

    EXPECT_FALSE(readEnvironmentMetricsPatch(req, res, patch));
    EXPECT_EQ(res.result(), boost::beast::http::status::bad_request);
    EXPECT_EQ(res.jsonValue["SetPoint@Message.ExtendedInfo"][0]["MessageId"],
              "Base.1.19.PropertyMissing");
}

TEST(BasePowerWattsPatch, readOnlyPropertyIsRejectedAsBadRequest)
{
    crow::Response res;
    crow::Request req = patchRequest(
        basePowerWattsBody(R"("SetPoint":1500,"AllowableMax":2000)"));
    EnvironmentMetricsPatch patch;

    EXPECT_FALSE(readEnvironmentMetricsPatch(req, res, patch));
    EXPECT_EQ(res.result(), boost::beast::http::status::bad_request);
    EXPECT_EQ(res.jsonValue["error"]["@Message.ExtendedInfo"][0]["MessageId"],
              "Base.1.19.PropertyUnknown");
}

TEST(BasePowerWattsPatch, unknownPropertyIsRejectedAsBadRequest)
{
    crow::Response res;
    crow::Request req =
        patchRequest(basePowerWattsBody(R"("SetPoint":1500,"Foo":1)"));
    EnvironmentMetricsPatch patch;

    EXPECT_FALSE(readEnvironmentMetricsPatch(req, res, patch));
    EXPECT_EQ(res.result(), boost::beast::http::status::bad_request);
    EXPECT_EQ(res.jsonValue["error"]["@Message.ExtendedInfo"][0]["MessageId"],
              "Base.1.19.PropertyUnknown");
}

TEST(BasePowerWattsPatch, wrongTypeIsRejectedAsBadRequest)
{
    crow::Response res;
    crow::Request req =
        patchRequest(basePowerWattsBody(R"("SetPoint":"high")"));
    EnvironmentMetricsPatch patch;

    EXPECT_FALSE(readEnvironmentMetricsPatch(req, res, patch));
    EXPECT_EQ(res.result(), boost::beast::http::status::bad_request);
    EXPECT_EQ(res.jsonValue["SetPoint@Message.ExtendedInfo"][0]["MessageId"],
              "Base.1.19.PropertyValueTypeError");
}

TEST(BasePowerWattsPatch, persistencyWrongTypeIsRejectedAsBadRequest)
{
    crow::Response res;
    crow::Request req = patchRequest(
        basePowerWattsBody(R"("SetPoint":1500,"Persistency":"yes")"));
    EnvironmentMetricsPatch patch;

    EXPECT_FALSE(readEnvironmentMetricsPatch(req, res, patch));
    EXPECT_EQ(res.result(), boost::beast::http::status::bad_request);
    EXPECT_EQ(res.jsonValue["Persistency@Message.ExtendedInfo"][0]["MessageId"],
              "Base.1.19.PropertyValueTypeError");
}

TEST(BasePowerWattsPatch, negativeSetPointIsRejectedAsBadRequest)
{
    crow::Response res;
    crow::Request req = patchRequest(basePowerWattsBody(R"("SetPoint":-1)"));
    EnvironmentMetricsPatch patch;

    EXPECT_FALSE(readEnvironmentMetricsPatch(req, res, patch));
    EXPECT_EQ(res.result(), boost::beast::http::status::bad_request);
}

TEST(BasePowerWattsPatch, outOfRangeFromNsmdIsBadRequest)
{
    auto resp = std::make_shared<bmcweb::AsyncResp>();
    nvidia_async_operation_utils::PatchBasePowerWattsCallback callback{
        resp, "SetPoint", "2301"};

    callback(std::string(
        nvidia_async_operation_utils::asyncStatusValueInvalidArgument));

    EXPECT_EQ(resp->res.result(), boost::beast::http::status::bad_request);
    EXPECT_EQ(
        resp->res.jsonValue["error"]["@Message.ExtendedInfo"][0]["MessageId"],
        "Base.1.19.PropertyValueIncorrect");
}

TEST(BasePowerWattsPatch, deviceRejectionStaysOperationFailed)
{
    auto resp = std::make_shared<bmcweb::AsyncResp>();
    nvidia_async_operation_utils::PatchBasePowerWattsCallback callback{
        resp, "SetPoint", "2301"};

    callback(std::string(
        nvidia_async_operation_utils::asyncStatusValueWriteFailure));

    EXPECT_EQ(resp->res.result(), boost::beast::http::status::bad_gateway);
    EXPECT_EQ(
        resp->res.jsonValue["error"]["@Message.ExtendedInfo"][0]["MessageId"],
        "Base.1.19.OperationFailed");
}

TEST(BasePowerWattsLookup, subtreeErrorIsInternalError)
{
    auto resp = std::make_shared<bmcweb::AsyncResp>();

    nvidia_env_utils::handleBasePowerWattsSubtree(
        resp, "GPU_0", 1500U, false,
        boost::system::errc::make_error_code(boost::system::errc::io_error),
        {});

    EXPECT_EQ(resp->res.result(),
              boost::beast::http::status::internal_server_error);
}

TEST(BasePowerWattsLookup, gpuIsMatchedByTheLastPathElement)
{
    auto resp = std::make_shared<bmcweb::AsyncResp>();
    const dbus::utility::MapperGetSubTreeResponse subtree = {
        {"/xyz/openbmc_project/inventory/system/processors/GPU_11", {}},
        {"/xyz/openbmc_project/inventory/system/processors/GPU_10", {}}};

    nvidia_env_utils::handleBasePowerWattsSubtree(resp, "GPU_1", 1500U, false,
                                                  {}, subtree);

    EXPECT_EQ(resp->res.result(), boost::beast::http::status::not_found);
    EXPECT_EQ(
        resp->res.jsonValue["error"]["@Message.ExtendedInfo"][0]["MessageId"],
        "Base.1.19.ResourceNotFound");
}

TEST(BasePowerWattsLookup, missingControlAssociationIsNotFound)
{
    auto resp = std::make_shared<bmcweb::AsyncResp>();

    nvidia_env_utils::handleBasePowerWattsEndpoints(resp, "GPU_0", 1500U, false,
                                                    {}, {});

    EXPECT_EQ(resp->res.result(), boost::beast::http::status::not_found);
    EXPECT_EQ(
        resp->res.jsonValue["error"]["@Message.ExtendedInfo"][0]["MessageId"],
        "Base.1.19.ResourceNotFound");
}

TEST(BasePowerWattsLookup, absentAssociationIsNotFound)
{
    auto resp = std::make_shared<bmcweb::AsyncResp>();

    nvidia_env_utils::handleBasePowerWattsEndpoints(
        resp, "GPU_0", 1500U, false,
        boost::system::error_code(EBADR, boost::system::system_category()), {});

    EXPECT_EQ(resp->res.result(), boost::beast::http::status::not_found);
}

TEST(BasePowerWattsLookup, associationFailureIsInternalError)
{
    auto resp = std::make_shared<bmcweb::AsyncResp>();

    nvidia_env_utils::handleBasePowerWattsEndpoints(
        resp, "GPU_0", 1500U, false,
        boost::system::errc::make_error_code(boost::system::errc::io_error),
        {});

    EXPECT_EQ(resp->res.result(),
              boost::beast::http::status::internal_server_error);
}

TEST(BasePowerWattsLookup, objectLookupErrorIsNotFound)
{
    auto resp = std::make_shared<bmcweb::AsyncResp>();

    nvidia_env_utils::handleBasePowerWattsObject(
        resp, "/xyz/openbmc_project/control/gpu0/base_power", "GPU_0", 1500U,
        false,
        boost::system::errc::make_error_code(boost::system::errc::io_error),
        {});

    EXPECT_EQ(resp->res.result(), boost::beast::http::status::not_found);
}

TEST(BasePowerWattsLookup, serviceWithoutPowerCapIsNotFound)
{
    auto resp = std::make_shared<bmcweb::AsyncResp>();
    const dbus::utility::MapperGetObject object = {
        {"xyz.openbmc_project.NSM", {"xyz.openbmc_project.Common.Progress"}}};

    nvidia_env_utils::handleBasePowerWattsObject(
        resp, "/xyz/openbmc_project/control/gpu0/base_power", "GPU_0", 1500U,
        false, {}, object);

    EXPECT_EQ(resp->res.result(), boost::beast::http::status::not_found);
    EXPECT_EQ(
        resp->res.jsonValue["error"]["@Message.ExtendedInfo"][0]["MessageId"],
        "Base.1.19.ResourceNotFound");
}

TEST(PowerLimitLookup, subtreeErrorIsInternalError)
{
    auto resp = std::make_shared<bmcweb::AsyncResp>();

    nvidia_env_utils::handleProcessorPowerLimitSubtree(
        resp, "GPU_0", 1500, false,
        boost::system::errc::make_error_code(boost::system::errc::io_error),
        {});

    EXPECT_EQ(resp->res.result(),
              boost::beast::http::status::internal_server_error);
}

TEST(PowerLimitLookup, processorIsMatchedByTheLastPathElement)
{
    auto resp = std::make_shared<bmcweb::AsyncResp>();
    const dbus::utility::MapperServiceMap accelerator = {
        {"xyz.openbmc_project.NSM",
         {"xyz.openbmc_project.Inventory.Item.Accelerator"}}};
    const dbus::utility::MapperGetSubTreeResponse subtree = {
        {"/xyz/openbmc_project/inventory/system/processors/GPU_11",
         accelerator},
        {"/xyz/openbmc_project/inventory/system/processors/GPU_10",
         accelerator}};

    nvidia_env_utils::handleProcessorPowerLimitSubtree(resp, "GPU_1", 1500,
                                                       false, {}, subtree);

    EXPECT_EQ(resp->res.result(), boost::beast::http::status::not_found);
    EXPECT_EQ(
        resp->res.jsonValue["error"]["@Message.ExtendedInfo"][0]["MessageId"],
        "Base.1.19.ResourceNotFound");
}

TEST(PowerLimitLookup, processorWithoutConnectionsIsNotFound)
{
    auto resp = std::make_shared<bmcweb::AsyncResp>();
    const dbus::utility::MapperGetSubTreeResponse subtree = {
        {"/xyz/openbmc_project/inventory/system/processors/GPU_0", {}}};

    nvidia_env_utils::handleProcessorPowerLimitSubtree(resp, "GPU_0", 1500,
                                                       false, {}, subtree);

    EXPECT_EQ(resp->res.result(), boost::beast::http::status::not_found);
}

TEST(PowerLimitLookup, cpuControlReadErrorIsInternalError)
{
    auto resp = std::make_shared<bmcweb::AsyncResp>();

    nvidia_env_utils::handleCpuPowerControls(
        resp, "CPU_0", 300,
        boost::system::errc::make_error_code(boost::system::errc::io_error),
        {});

    EXPECT_EQ(resp->res.result(),
              boost::beast::http::status::internal_server_error);
}

TEST(PowerLimitLookup, cpuWithoutPowerControlsChangesNothing)
{
    auto resp = std::make_shared<bmcweb::AsyncResp>();

    nvidia_env_utils::handleCpuPowerControls(resp, "CPU_0", 300, {}, {});

    EXPECT_EQ(resp->res.result(), boost::beast::http::status::ok);
    EXPECT_TRUE(resp->res.jsonValue.empty());
}

} // namespace
} // namespace redfish::nvidia_processor_utils
