#include "async_resp.hpp"
#include "dbus_utility.hpp"
#include "generated/enums/resource.hpp"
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
    EXPECT_EQ(err["code"], "Base.1.21.ServiceTemporarilyUnavailable");
    const nlohmann::json& info = err["@Message.ExtendedInfo"][0];
    EXPECT_EQ(info["MessageId"], "Base.1.21.ServiceTemporarilyUnavailable");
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
              "Base.1.21.PropertyValueTypeError");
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
              "Base.1.21.PropertyMissing");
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
              "Base.1.21.PropertyUnknown");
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
              "Base.1.21.PropertyUnknown");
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
              "Base.1.21.PropertyValueTypeError");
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
              "Base.1.21.PropertyValueTypeError");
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
        "Base.1.21.PropertyValueIncorrect");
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
        "Base.1.21.OperationFailed");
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
        "Base.1.21.ResourceNotFound");
}

TEST(BasePowerWattsLookup, missingControlAssociationIsNotFound)
{
    auto resp = std::make_shared<bmcweb::AsyncResp>();

    nvidia_env_utils::handleBasePowerWattsEndpoints(resp, "GPU_0", 1500U, false,
                                                    {}, {});

    EXPECT_EQ(resp->res.result(), boost::beast::http::status::not_found);
    EXPECT_EQ(
        resp->res.jsonValue["error"]["@Message.ExtendedInfo"][0]["MessageId"],
        "Base.1.21.ResourceNotFound");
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
        "Base.1.21.ResourceNotFound");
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
        "Base.1.21.ResourceNotFound");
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

// --- Oem.Nvidia GPU PState gating ---
//
// Covers the SRD §4.3 rule that `Oem.Nvidia.PState` MUST be `null` whenever
// the GPU driver is not confirmed Loaded, independent of the order in which
// the two D-Bus reads land in getGpuPStateDriverData(), and MUST be absent
// when the GPU has no com.nvidia.Gpu.PState interface. The driver signal
// itself is NOT emitted on ProcessorMetrics any more — it is served via
// `SoftwareInventory.Status.State` per Linda's redfish !1705 review ask —
// so these tests only assert on `PState` and verify that `DriverLoaded`
// is NOT present in the Oem.Nvidia node.
//
// Additional coverage below exercises the tri-state classifier
// `toGpuDriverLoaded()` and the `toSwInvStatusState()` projection used by
// update_service.hpp for the SoftwareInventory.Status.State mapping.

constexpr const char* kDriverLoaded =
    "com.nvidia.Gpu.DriverState.DriverStateType.Loaded";
constexpr const char* kDriverNotLoaded =
    "com.nvidia.Gpu.DriverState.DriverStateType.NotLoaded";
constexpr const char* kDriverUnknown =
    "com.nvidia.Gpu.DriverState.DriverStateType.Unknown";
constexpr const char* kPStateP5 = "com.nvidia.Gpu.PState.PStateType.P5";
constexpr const char* kPStateUnknown =
    "com.nvidia.Gpu.PState.PStateType.Unknown";
constexpr const char* kGpuMetricsType =
    "#NvidiaProcessorMetrics.v1_8_0.NvidiaGPUProcessorMetrics";

TEST(ApplyGpuPStateDriverGating, DriverLoadedAndKnownPState)
{
    GpuPStateDriverState s;
    s.driverStatus = GpuPStateDriverState::Status::Value;
    s.driverRaw = kDriverLoaded;
    s.pstateStatus = GpuPStateDriverState::Status::Value;
    s.pstateRaw = kPStateP5;

    nlohmann::json root = nlohmann::json::object();
    applyGpuPStateDriverGating(root, s);

    const nlohmann::json& nvidia = root.at("Oem").at("Nvidia");
    EXPECT_EQ(nvidia.at("@odata.type"), kGpuMetricsType);

    EXPECT_EQ(nvidia.at("PState"), "P5");
    EXPECT_FALSE(nvidia.contains("DriverLoaded"));
}

TEST(ApplyGpuPStateDriverGating, DriverNotLoadedForcesPStateNull)
{
    // The crucial contract: even if the PState reader reports a valid
    // "P5" (stale from before the driver crashed), the gating helper must
    // suppress it because the driver is not Loaded.
    GpuPStateDriverState s;
    s.driverStatus = GpuPStateDriverState::Status::Value;
    s.driverRaw = kDriverNotLoaded;
    s.pstateStatus = GpuPStateDriverState::Status::Value;
    s.pstateRaw = kPStateP5;

    nlohmann::json root = nlohmann::json::object();
    applyGpuPStateDriverGating(root, s);

    const nlohmann::json& nvidia = root.at("Oem").at("Nvidia");
    EXPECT_EQ(nvidia.at("@odata.type"), kGpuMetricsType);

    EXPECT_EQ(nvidia.at("PState"), nullptr);
    EXPECT_FALSE(nvidia.contains("DriverLoaded"));
}

TEST(ApplyGpuPStateDriverGating, DriverUnknownKeepsPStateNull)
{
    GpuPStateDriverState s;
    s.driverStatus = GpuPStateDriverState::Status::Value;
    s.driverRaw = kDriverUnknown;
    s.pstateStatus = GpuPStateDriverState::Status::Value;
    s.pstateRaw = kPStateP5;

    nlohmann::json root = nlohmann::json::object();
    applyGpuPStateDriverGating(root, s);

    const nlohmann::json& nvidia = root.at("Oem").at("Nvidia");
    EXPECT_EQ(nvidia.at("@odata.type"), kGpuMetricsType);

    EXPECT_EQ(nvidia.at("PState"), nullptr);
    EXPECT_FALSE(nvidia.contains("DriverLoaded"));
}

TEST(ApplyGpuPStateDriverGating, DriverInterfaceMissingKeepsPStateNull)
{
    GpuPStateDriverState s;
    s.driverStatus = GpuPStateDriverState::Status::InterfaceMissing;
    s.pstateStatus = GpuPStateDriverState::Status::Value;
    s.pstateRaw = kPStateP5;

    nlohmann::json root = nlohmann::json::object();
    applyGpuPStateDriverGating(root, s);

    const nlohmann::json& nvidia = root.at("Oem").at("Nvidia");
    EXPECT_EQ(nvidia.at("@odata.type"), kGpuMetricsType);

    EXPECT_EQ(nvidia.at("PState"), nullptr);
    EXPECT_FALSE(nvidia.contains("DriverLoaded"));
}

TEST(ApplyGpuPStateDriverGating, DriverLoadedWithPStateUnknownIsNull)
{
    // Driver reads Loaded but nsmd still publishes Unknown (its
    // driver-not-loaded value) because the two reads raced. Unknown is
    // not a Redfish PStateType member, so PState must be null.
    GpuPStateDriverState s;
    s.driverStatus = GpuPStateDriverState::Status::Value;
    s.driverRaw = kDriverLoaded;
    s.pstateStatus = GpuPStateDriverState::Status::Value;
    s.pstateRaw = kPStateUnknown;

    nlohmann::json root = nlohmann::json::object();
    applyGpuPStateDriverGating(root, s);

    const nlohmann::json& nvidia = root.at("Oem").at("Nvidia");
    EXPECT_EQ(nvidia.at("@odata.type"), kGpuMetricsType);

    EXPECT_EQ(nvidia.at("PState"), nullptr);
    EXPECT_FALSE(nvidia.contains("DriverLoaded"));
}

TEST(ApplyGpuPStateDriverGating, DriverLoadedWithPStateUndeterminedIsNull)
{
    // PState interface is hosted but GetAll carried no decodable value:
    // the P-state could not be determined, so PState is null, not absent.
    GpuPStateDriverState s;
    s.driverStatus = GpuPStateDriverState::Status::Value;
    s.driverRaw = kDriverLoaded;
    s.pstateStatus = GpuPStateDriverState::Status::Value;

    nlohmann::json root = nlohmann::json::object();
    applyGpuPStateDriverGating(root, s);

    const nlohmann::json& nvidia = root.at("Oem").at("Nvidia");
    EXPECT_EQ(nvidia.at("@odata.type"), kGpuMetricsType);

    ASSERT_TRUE(nvidia.contains("PState"));
    EXPECT_EQ(nvidia.at("PState"), nullptr);
    EXPECT_FALSE(nvidia.contains("DriverLoaded"));
}

TEST(ApplyGpuPStateDriverGating, DriverLoadedWithPStateInterfaceMissingOmits)
{
    // No PState interface: the GPU does not support P-state telemetry, so
    // the property must be absent rather than null.
    GpuPStateDriverState s;
    s.driverStatus = GpuPStateDriverState::Status::Value;
    s.driverRaw = kDriverLoaded;
    s.pstateStatus = GpuPStateDriverState::Status::InterfaceMissing;

    nlohmann::json root = nlohmann::json::object();
    applyGpuPStateDriverGating(root, s);

    EXPECT_TRUE(root.empty());
}

TEST(ApplyGpuPStateDriverGating, DriverNotLoadedWithPStateInterfaceMissingOmits)
{
    GpuPStateDriverState s;
    s.driverStatus = GpuPStateDriverState::Status::Value;
    s.driverRaw = kDriverNotLoaded;
    s.pstateStatus = GpuPStateDriverState::Status::InterfaceMissing;

    nlohmann::json root = nlohmann::json::object();
    applyGpuPStateDriverGating(root, s);

    EXPECT_TRUE(root.empty());
}

TEST(ApplyGpuPStateDriverGating, PStateInterfaceMissingLeavesResponseUntouched)
{
    // A GPU without the PState interface (a platform that has not opted
    // in) must keep exactly the response it had: no Oem.Nvidia node, no
    // @odata.type, no PState.
    GpuPStateDriverState s;
    s.driverStatus = GpuPStateDriverState::Status::InterfaceMissing;
    s.pstateStatus = GpuPStateDriverState::Status::InterfaceMissing;

    nlohmann::json root = {{"Id", "ProcessorMetrics"}};
    const nlohmann::json before = root;
    applyGpuPStateDriverGating(root, s);

    EXPECT_EQ(root, before);
}

TEST(ApplyGpuPStateDriverGating, PStateInterfaceMissingOnNullRootIsNoOp)
{
    GpuPStateDriverState s;
    s.driverStatus = GpuPStateDriverState::Status::InterfaceMissing;
    s.pstateStatus = GpuPStateDriverState::Status::InterfaceMissing;

    nlohmann::json root;
    applyGpuPStateDriverGating(root, s);

    EXPECT_TRUE(root.is_null());
}

TEST(ApplyGpuPStateDriverGating, KeepsOtherOemNvidiaProperties)
{
    // Other ProcessorMetrics handlers populate Oem.Nvidia too; the helper
    // must add to that node rather than replace it.
    GpuPStateDriverState s;
    s.driverStatus = GpuPStateDriverState::Status::Value;
    s.driverRaw = kDriverLoaded;
    s.pstateStatus = GpuPStateDriverState::Status::Value;
    s.pstateRaw = kPStateP5;

    nlohmann::json root;
    root["Oem"]["Nvidia"]["PowerBreakPerformanceState"] = "Normal";
    applyGpuPStateDriverGating(root, s);

    const nlohmann::json& nvidia = root.at("Oem").at("Nvidia");
    EXPECT_EQ(nvidia.at("PowerBreakPerformanceState"), "Normal");
    EXPECT_EQ(nvidia.at("PState"), "P5");
    EXPECT_EQ(nvidia.at("@odata.type"), kGpuMetricsType);
}

// --- Driver tri-state classifier + SoftwareInventory.Status.State mapping ---
//
// These are the helpers that update_service.hpp consumes to project the
// GPU driver signal onto the existing SoftwareInventory.Status.State
// surface (Enabled / Disabled / UnavailableOffline). No OEM schema
// extension is involved.

TEST(ToGpuDriverLoaded, ClassifiesLoaded)
{
    EXPECT_EQ(toGpuDriverLoaded(kDriverLoaded), GpuDriverLoaded::Loaded);
}

TEST(ToGpuDriverLoaded, ClassifiesNotLoaded)
{
    EXPECT_EQ(toGpuDriverLoaded(kDriverNotLoaded), GpuDriverLoaded::NotLoaded);
}

TEST(ToGpuDriverLoaded, ClassifiesUnknownAsUnknown)
{
    EXPECT_EQ(toGpuDriverLoaded(kDriverUnknown), GpuDriverLoaded::Unknown);
}

TEST(ToGpuDriverLoaded, ClassifiesUnrecognisedAsUnknown)
{
    EXPECT_EQ(toGpuDriverLoaded("something.else"), GpuDriverLoaded::Unknown);
    EXPECT_EQ(toGpuDriverLoaded(""), GpuDriverLoaded::Unknown);
}

// Compare the projection result as rendered on the JSON surface it
// actually flows onto. nlohmann::json has a SERIALIZE_ENUM macro for
// resource::State (see generated/enums/resource.hpp), so assigning the
// returned enum into a json value yields the DMTF identifier string;
// GTest can compare that string without needing an operator<< overload
// on the scoped enum. This mirrors how sensor_utils_test.cpp verifies
// Status.State projections against the resource::State enum.
TEST(ToSwInvStatusState, MapsLoadedToEnabled)
{
    nlohmann::json j = toSwInvStatusState(GpuDriverLoaded::Loaded);
    EXPECT_EQ(j, resource::State::Enabled);
    EXPECT_EQ(j, "Enabled");
}

TEST(ToSwInvStatusState, MapsNotLoadedToDisabled)
{
    nlohmann::json j = toSwInvStatusState(GpuDriverLoaded::NotLoaded);
    EXPECT_EQ(j, resource::State::Disabled);
    EXPECT_EQ(j, "Disabled");
}

TEST(ToSwInvStatusState, MapsUnknownToUnavailableOffline)
{
    nlohmann::json j = toSwInvStatusState(GpuDriverLoaded::Unknown);
    EXPECT_EQ(j, resource::State::UnavailableOffline);
    EXPECT_EQ(j, "UnavailableOffline");
}

} // namespace
} // namespace redfish::nvidia_processor_utils
