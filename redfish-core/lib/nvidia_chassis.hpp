#pragma once

#include "bmcweb_config.h"

#include "app.hpp"
#include "async_resp.hpp"
#include "dbus_singleton.hpp"
#include "dbus_utility.hpp"
#include "erot_chassis.hpp"
#include "error_messages.hpp"
#include "generated/enums/action_info.hpp"
#include "http_request.hpp"
#include "registries/privilege_registry.hpp"
#include "utils/chassis_utils.hpp"
#include "utils/json_utils.hpp"
#include "utils/nvidia_astra_utils.hpp"
#include "utils/nvidia_chassis_util.hpp"
#include "utils/nvidia_platform_power_cycle_utils.hpp"

#include <boost/beast/http/field.hpp>
#include <boost/beast/http/verb.hpp>
#include <boost/system/error_code.hpp>
#include <boost/url/format.hpp>
#include <nlohmann/json.hpp>
#include <sdbusplus/message/types.hpp>

#include <algorithm>
#include <array>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace redfish
{
// Forward declarations
void handleChassisGetNoRequestParameter(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisId);
void handleChassisPatch(App& app, const crow::Request& req,
                        const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
                        const std::string& chassisId);
void doChassisPowerCycle(const std::shared_ptr<bmcweb::AsyncResp>& asyncResp);

namespace nvidia_chassis
{
/**
 * @brief Handle chassis GET request with EROT chassis support
 *
 * This function checks for EROT chassis and routes accordingly.
 * DMTF code: Standard chassis handling
 * OEM Code: EROT chassis detection and routing
 */
inline void handleChassisGetPreCheck(
    crow::App& app, const crow::Request& req,
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisId)
{
    if (!redfish::setUpRedfishRoute(app, req, asyncResp))
    {
        return;
    }
    // Install before the ERoT branch below: ERoT and IRoT chassis are built
    // by getEROTChassis() and never reach handleChassisGetAllProperties(), so
    // installing further down would leave their responses with no
    // Oem.Nvidia.@odata.type at all.
    redfish::nvidia_chassis_utils::installChassisOemResponseHandler(asyncResp);
    redfish::nvidia_chassis_utils::isEROTChassis(
        chassisId, [asyncResp, chassisId](bool isEROT, bool isCpuEROT) {
            if (isEROT)
            {
                BMCWEB_LOG_DEBUG(" EROT chassis");
                getEROTChassis(asyncResp, chassisId, isCpuEROT);
            }
            else
            {
                // Call standard chassis handler for non-EROT chassis
                handleChassisGetNoRequestParameter(asyncResp, chassisId);
            }
        });
}

/**
 * @brief Handle chassis PATCH request with EROT chassis support
 *
 * This function checks for EROT chassis and routes accordingly.
 * DMTF code: Standard chassis handling
 * OEM Code: EROT chassis detection and routing
 */
inline void handleChassisPatchReq(
    crow::App& app, const crow::Request& req,
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisId)
{
    if (!redfish::setUpRedfishRoute(app, req, asyncResp))
    {
        return;
    }
    redfish::nvidia_chassis_utils::isEROTChassis(
        chassisId,
        [&app, &req, asyncResp, chassisId](bool isEROT, bool isCpuEROT) {
            if (isEROT)
            {
                BMCWEB_LOG_DEBUG(" EROT chassis");
                handleEROTChassisPatch(req, asyncResp, chassisId, isCpuEROT);
            }
            else
            {
                // Call standard chassis handler for non-EROT chassis
                handleChassisPatch(app, req, asyncResp, chassisId);
            }
        });
}

/**
 * @brief Power cycle the chassis
 *
 * This function handles the power cycle operation for chassis reset.
 */
inline void powerCycle(const std::shared_ptr<bmcweb::AsyncResp>& asyncResp)
{
    dbus::utility::getSubTreePaths(
        "/", 0,
        std::array<std::string_view, 1>{"xyz.openbmc_project.State.Host"},
        [asyncResp](const boost::system::error_code& ec,
                    const std::vector<std::string>& hostList) {
            if (ec)
            {
                doChassisPowerCycle(asyncResp);
            }
            std::string objectPath = "/xyz/openbmc_project/state/host_system0";
            if ((std::find(hostList.begin(), hostList.end(), objectPath)) ==
                hostList.end())
            {
                objectPath = "/xyz/openbmc_project/state/host0";
            }
            dbus::utility::getProperty<std::string>(
                "xyz.openbmc_project.State.Host", objectPath,
                "xyz.openbmc_project.State.Host", "CurrentHostState",
                [asyncResp, objectPath](const boost::system::error_code& ec2,
                                        const std::string& hostState) {
                    if (ec2)
                    {
                        BMCWEB_LOG_DEBUG("[mapper] Bad D-Bus request error: ",
                                         ec2);
                        messages::internalError(asyncResp->res);
                        return;
                    }
                    if (hostState ==
                        "xyz.openbmc_project.State.Host.HostState.Running")
                    {
                        dbus::utility::setProperty(
                            "xyz.openbmc_project.State.Host", objectPath,
                            "xyz.openbmc_project.State.Host",
                            "RequestedHostTransition",
                            "xyz.openbmc_project.State.Host.Transition.Reboot",
                            [asyncResp,
                             objectPath](const boost::system::error_code& ec3) {
                                // Use "Set" method to set the property
                                // value.
                                if (ec3)
                                {
                                    BMCWEB_LOG_DEBUG(
                                        "[Set] Bad D-Bus request error: ", ec3);
                                    messages::internalError(asyncResp->res);
                                    return;
                                }

                                messages::success(asyncResp->res);
                            });
                    }
                    else
                    {
                        doChassisPowerCycle(asyncResp);
                    }
                });
        });
}

/**
 * @brief Validate whether the chassis reset action is available.
 *
 * Rejects unknown chassis IDs and EROT chassis, then invokes the supplied
 * callback for supported chassis.
 *
 * @tparam Callback Function type called after the availability checks pass.
 * @param asyncResp Async response object.
 * @param chassisId Chassis identifier from the Redfish URI.
 * @param validChassisPath Chassis inventory path if the chassis exists.
 * @param callback Continuation to run when reset is supported.
 */
template <typename Callback>
inline void getChassisResetCapabilities(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisId,
    const std::optional<std::string>& validChassisPath, Callback&& callback)
{
    if (!validChassisPath)
    {
        messages::resourceNotFound(asyncResp->res, "Chassis", chassisId);
        return;
    }

    if constexpr (BMCWEB_NVIDIA_OEM_PROPERTIES)
    {
        redfish::nvidia_chassis_utils::isEROTChassis(
            chassisId,
            [asyncResp, chassisId, callback = std::forward<Callback>(callback)](
                bool isEROT, [[maybe_unused]] bool isCpuEROT) {
                if (isEROT)
                {
                    BMCWEB_LOG_DEBUG("EROT chassis");
                    messages::resourceNotFound(asyncResp->res, "Chassis",
                                               chassisId);
                    return;
                }

                callback();
            });
    }
    else
    {
        callback();
    }
}

/**
 * @brief Continue a ForceRestart request once the power-cycle object of the
 * chassis is known.
 *
 * @param asyncResp Async response object.
 * @param resetType Requested ResetType.
 * @param ec Error from finding the power-cycle object.
 * @param component Power-cycle object of the chassis, if it has one.
 */
inline void afterGetComponentPowerCycleForReset(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& resetType, const boost::system::error_code& ec,
    const std::optional<nvidia_platform_power_cycle::ComponentPowerCycle>&
        component)
{
    if (ec)
    {
        messages::internalError(asyncResp->res);
        return;
    }
    if (!component || !nvidia_platform_power_cycle::supports(
                          component->capabilities,
                          nvidia_platform_power_cycle::componentPowerCycle))
    {
        messages::actionParameterValueNotInList(asyncResp->res, resetType,
                                                "ResetType", "Chassis.Reset");
        return;
    }
    nvidia_platform_power_cycle::requestComponentPowerCycle(
        asyncResp, *component, resetType, "Chassis.Reset");
}

/**
 * @brief Parse and execute the chassis reset action payload.
 *
 * Reconstructs a request from the saved body and content type so the common
 * JSON action parser can preserve normal content-type validation.
 *
 * @param asyncResp Async response object.
 * @param chassisId Chassis identifier from the Redfish URI.
 * @param chassisPath Chassis inventory object path.
 * @param requestBody HTTP request body containing the ResetType parameter.
 * @param contentType HTTP Content-Type header from the original request.
 */
inline void runChassisResetAction(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisId, const std::string& chassisPath,
    const std::string& requestBody, const std::string& contentType)
{
    std::error_code ec;
    crow::Request req(requestBody, ec);
    req.addHeader(boost::beast::http::field::content_type, contentType);
    std::string resetType{};
    if (!json_util::readJsonAction(req, asyncResp->res, "ResetType", resetType))
    {
        return;
    }

    if (resetType == "PowerCycle")
    {
        powerCycle(asyncResp);
        return;
    }
    if (resetType == "FullPowerCycle")
    {
        if (chassisId != BMCWEB_PLATFORM_CHASSIS_NAME)
        {
            messages::actionParameterValueNotInList(
                asyncResp->res, resetType, "ResetType", "Chassis.Reset");
            return;
        }
        nvidia_platform_power_cycle::requestFullPowerCycle(asyncResp, 0,
                                                           "Chassis.Reset");
        return;
    }
    if (resetType == "ForceRestart")
    {
        nvidia_platform_power_cycle::getComponentPowerCycle(
            chassisPath, std::bind_front(afterGetComponentPowerCycleForReset,
                                         asyncResp, resetType));
        return;
    }

    BMCWEB_LOG_DEBUG("Invalid property value for ResetType: {}", resetType);
    messages::actionParameterValueNotInList(asyncResp->res, resetType,
                                            "ResetType", "Chassis.Reset");
}

/**
 * @brief Continue chassis reset POST handling after chassis path validation.
 *
 * @param asyncResp Async response object.
 * @param chassisId Chassis identifier from the Redfish URI.
 * @param requestBody HTTP request body captured before the async lookup.
 * @param contentType HTTP Content-Type header captured before the async lookup.
 * @param validChassisPath Chassis inventory path if the chassis exists.
 */
inline void doChassisResetActionPost(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisId, const std::string& requestBody,
    const std::string& contentType,
    const std::optional<std::string>& validChassisPath)
{
    getChassisResetCapabilities(
        asyncResp, chassisId, validChassisPath,
        std::bind_front(runChassisResetAction, asyncResp, chassisId,
                        validChassisPath.value_or(std::string()), requestBody,
                        contentType));
}

/**
 * @brief Handle POST requests to the Chassis.Reset action.
 *
 * Validates route access and feature availability, then checks that the target
 * chassis exists before parsing and executing the reset action.
 *
 * @param app Crow application.
 * @param req Incoming HTTP request.
 * @param asyncResp Async response object.
 * @param chassisId Chassis identifier from the Redfish URI.
 */
inline void nvidiaChassisResetActionInfoPost(
    App& app, const crow::Request& req,
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisId)
{
    if (!redfish::setUpRedfishRoute(app, req, asyncResp))
    {
        return;
    }
    BMCWEB_LOG_DEBUG("Post Chassis Reset.");

    if constexpr (!BMCWEB_HOST_OS_FEATURES)
    {
        BMCWEB_LOG_DEBUG("BMCWEB_HOST_OS_FEATURES is disabled");
        messages::resourceNotFound(asyncResp->res, "Chassis", chassisId);
        return;
    }

    std::string requestBody = req.body();
    std::string contentType = std::string(
        req.getHeaderValue(boost::beast::http::field::content_type));
    chassis_utils::getValidChassisPath(
        asyncResp, chassisId,
        std::bind_front(doChassisResetActionPost, asyncResp, chassisId,
                        requestBody, contentType));
}

/**
 * @brief Populate the ResetActionInfo response body for chassis reset.
 *
 * @param asyncResp Async response object.
 * @param chassisId Chassis identifier from the Redfish URI.
 * @param supportsFullPowerCycle Whether FullPowerCycle is offered.
 * @param supportsComponentPowerCycle Whether ForceRestart, the power cycle of
 * this chassis component only, is offered.
 * @param componentPowerCycleDescription What ForceRestart power-cycles, as
 * reported by the power-cycle object; may be empty.
 */
inline void populateChassisResetActionInfo(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisId, bool supportsFullPowerCycle,
    bool supportsComponentPowerCycle,
    const std::string& componentPowerCycleDescription)
{
    asyncResp->res.jsonValue["@odata.type"] = "#ActionInfo.v1_1_2.ActionInfo";
    asyncResp->res.jsonValue["@odata.id"] = boost::urls::format(
        "/redfish/v1/Chassis/{}/ResetActionInfo", chassisId);
    asyncResp->res.jsonValue["Name"] = "Reset Action Info";
    asyncResp->res.jsonValue["Id"] = "ResetActionInfo";

    nlohmann::json::array_t parameters;
    nlohmann::json::object_t parameter;
    parameter["Name"] = "ResetType";
    parameter["Required"] = true;
    parameter["DataType"] = action_info::ParameterTypes::String;
    nlohmann::json::array_t allowed;
    allowed.emplace_back("PowerCycle");
    if (supportsFullPowerCycle)
    {
        allowed.emplace_back("FullPowerCycle");
    }
    if (supportsComponentPowerCycle)
    {
        // AllowableValueDescriptions was added in ActionInfo v1_4_0.
        asyncResp->res.jsonValue["@odata.type"] =
            "#ActionInfo.v1_4_2.ActionInfo";
        allowed.emplace_back("ForceRestart");
        nlohmann::json::array_t descriptions;
        descriptions.emplace_back("Power cycle the system.");
        if (supportsFullPowerCycle)
        {
            descriptions.emplace_back(nullptr);
        }
        if (componentPowerCycleDescription.empty())
        {
            descriptions.emplace_back(nullptr);
        }
        else
        {
            descriptions.emplace_back(componentPowerCycleDescription);
        }
        parameter["AllowableValueDescriptions"] = std::move(descriptions);
    }
    parameter["AllowableValues"] = std::move(allowed);
    parameters.emplace_back(std::move(parameter));

    asyncResp->res.jsonValue["Parameters"] = std::move(parameters);
}

inline void afterGetChassisFullPowerCycleSupport(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisId, bool supportsComponentPowerCycle,
    const std::string& componentPowerCycleDescription,
    const boost::system::error_code& ec, bool supportsFullPowerCycle)
{
    if (ec)
    {
        BMCWEB_LOG_DEBUG("Platform power-cycle capability not available: {}",
                         ec);
        supportsFullPowerCycle = false;
    }
    populateChassisResetActionInfo(asyncResp, chassisId, supportsFullPowerCycle,
                                   supportsComponentPowerCycle,
                                   componentPowerCycleDescription);
}

/**
 * @brief Continue ResetActionInfo once the power-cycle object of the chassis
 * is known.
 *
 * @param asyncResp Async response object.
 * @param chassisId Chassis identifier from the Redfish URI.
 * @param ec Error from finding the power-cycle object.
 * @param component Power-cycle object of the chassis, if it has one.
 */
inline void afterGetChassisComponentPowerCycle(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisId, const boost::system::error_code& ec,
    const std::optional<nvidia_platform_power_cycle::ComponentPowerCycle>&
        component)
{
    bool supportsComponentPowerCycle = false;
    std::string componentPowerCycleDescription;
    if (ec)
    {
        BMCWEB_LOG_DEBUG("Chassis power-cycle object not available: {}", ec);
    }
    else if (component)
    {
        supportsComponentPowerCycle = nvidia_platform_power_cycle::supports(
            component->capabilities,
            nvidia_platform_power_cycle::componentPowerCycle);
        componentPowerCycleDescription = component->description;
    }

    if (chassisId != BMCWEB_PLATFORM_CHASSIS_NAME)
    {
        populateChassisResetActionInfo(asyncResp, chassisId, false,
                                       supportsComponentPowerCycle,
                                       componentPowerCycleDescription);
        return;
    }
    nvidia_platform_power_cycle::getFullPowerCycleSupport(
        0, std::bind_front(afterGetChassisFullPowerCycleSupport, asyncResp,
                           chassisId, supportsComponentPowerCycle,
                           std::move(componentPowerCycleDescription)));
}

inline void getChassisPowerCycleActionInfo(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisId, const std::string& chassisPath)
{
    nvidia_platform_power_cycle::getComponentPowerCycle(
        chassisPath, std::bind_front(afterGetChassisComponentPowerCycle,
                                     asyncResp, chassisId));
}

/**
 * @brief Continue ResetActionInfo GET handling after chassis path validation.
 *
 * @param asyncResp Async response object.
 * @param chassisId Chassis identifier from the Redfish URI.
 * @param validChassisPath Chassis inventory path if the chassis exists.
 */
inline void doChassisResetActionInfoGet(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisId,
    const std::optional<std::string>& validChassisPath)
{
    getChassisResetCapabilities(
        asyncResp, chassisId, validChassisPath,
        std::bind_front(getChassisPowerCycleActionInfo, asyncResp, chassisId,
                        validChassisPath.value_or(std::string())));
}

/**
 * @brief Handle GET requests for chassis ResetActionInfo.
 *
 * Validates route access and feature availability, then checks that the target
 * chassis supports the reset action before returning the ActionInfo body.
 *
 * @param app Crow application.
 * @param req Incoming HTTP request.
 * @param asyncResp Async response object.
 * @param chassisId Chassis identifier from the Redfish URI.
 */
inline void nvidiaChassisResetActionInfoGet(
    App& app, const crow::Request& req,
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisId)
{
    if (!redfish::setUpRedfishRoute(app, req, asyncResp))
    {
        return;
    }
    if constexpr (!BMCWEB_HOST_OS_FEATURES)
    {
        BMCWEB_LOG_DEBUG("BMCWEB_HOST_OS_FEATURES is disabled");
        messages::resourceNotFound(asyncResp->res, "Chassis", chassisId);
        return;
    }

    chassis_utils::getValidChassisPath(
        asyncResp, chassisId,
        std::bind_front(doChassisResetActionInfoGet, asyncResp, chassisId));
}

inline void afterChassisSpiInterfacesFound(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisId, const boost::system::error_code& ec,
    const dbus::utility::MapperGetSubTreePathsResponse& paths)
{
    BMCWEB_LOG_DEBUG("afterChassisSpiInterfacesFound");
    if (ec || paths.empty())
    {
        BMCWEB_LOG_DEBUG(
            "No SPI interface object paths found for chassisId: {}", chassisId);
        return;
    }

    int objPathCount = 0;
    for (const auto& path : paths)
    {
        if (path.find(chassisId) != std::string::npos)
        {
            objPathCount++;
        }
    }
    if (objPathCount != 1)
    {
        BMCWEB_LOG_ERROR(
            "Multiple SPI interface object paths {} found for chassisId: {}",
            objPathCount, chassisId);
        return;
    }

    nlohmann::json& oemActions = asyncResp->res.jsonValue["Actions"]["Oem"];
    oemActions["#NvidiaChassis.VariableSpiErase"]["target"] =
        boost::urls::format(
            "/redfish/v1/Chassis/{}/Actions/Oem/NvidiaChassis.VariableSpiErase",
            chassisId);

    oemActions["#NvidiaChassis.VariableSpiRead"]["target"] =
        boost::urls::format(
            "/redfish/v1/Chassis/{}/Actions/Oem/NvidiaChassis.VariableSpiRead",
            chassisId);
}

inline void afterChassisSetRecoveryModeInterfacesFound(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisId, const boost::system::error_code& ec,
    const dbus::utility::MapperGetSubTreePathsResponse& paths)
{
    if (ec)
    {
        return;
    }

    if (paths.empty())
    {
        return;
    }

    int objPathCount = 0;
    for (const auto& path : paths)
    {
        if (std::filesystem::path(path).filename() == chassisId)
        {
            objPathCount++;
        }
    }
    if (objPathCount == 0)
    {
        // Not all chassis support SetRecoveryMode; skip silently.
        return;
    }
    if (objPathCount > 1)
    {
        BMCWEB_LOG_ERROR(
            "Multiple SetRecoveryMode interface object paths {} found for chassisId: {}",
            objPathCount, chassisId);
        return;
    }

    nlohmann::json& oemActions = asyncResp->res.jsonValue["Actions"]["Oem"];
    oemActions["#NvidiaChassis.SetRecoveryMode"]["target"] =
        boost::urls::format(
            "/redfish/v1/Chassis/{}/Actions/Oem/NvidiaChassis.SetRecoveryMode",
            chassisId);
}

inline void afterChassisAstraInterfacesFound(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisId, const boost::system::error_code& ec,
    const dbus::utility::MapperGetSubTreeResponse& subtree)
{
    if (ec)
    {
        return;
    }
    std::optional<nvidia_oem_chassis_astra::AstraResource> resource =
        nvidia_oem_chassis_astra::AstraResource::fromSubtree(chassisId,
                                                             subtree);
    if (!resource)
    {
        return;
    }
    asyncResp->res.jsonValue["Oem"]["Nvidia"]["Astra"]["@odata.id"] =
        resource->uri();
}

inline void afterChassisValidatedForAstra(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisId,
    const std::optional<std::string>& validChassisPath)
{
    if (!validChassisPath)
    {
        return;
    }

    dbus::utility::getSubTree(*validChassisPath, 0,
                              std::array<std::string_view, 1>{
                                  nvidia_oem_chassis_astra::astraInterface},
                              std::bind_front(afterChassisAstraInterfacesFound,
                                              asyncResp, chassisId));
}

/**
 * @brief Get chassis OEM NVIDIA properties and actions
 *
 * This function detects and adds NVIDIA-specific chassis OEM actions
 */
inline void getChassisOemNvidiaProperties(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisId)
{
    if constexpr (!BMCWEB_NVIDIA_OEM_PROPERTIES)
    {
        // Nothing to do if the option isn't enabled
        return;
    }

    // Detect and add SPI interface actions
    std::array<std::string_view, 1> spiInterfaces{"com.nvidia.GraceSPI"};
    dbus::utility::getSubTreePaths(
        "/xyz/openbmc_project/inventory", 0, spiInterfaces,
        std::bind_front(afterChassisSpiInterfacesFound, asyncResp, chassisId));

    // Detect and add SetRecoveryMode action for non-platform chassis.
    // Platform chassis uses SetCPURecoveryMode instead.
    if (chassisId != BMCWEB_PLATFORM_CHASSIS_NAME)
    {
        std::array<std::string_view, 1> recoveryInterfaces{
            "com.nvidia.SetRecoveryMode"};
        dbus::utility::getSubTreePaths(
            "/xyz/openbmc_project/inventory", 0, recoveryInterfaces,
            std::bind_front(afterChassisSetRecoveryModeInterfacesFound,
                            asyncResp, chassisId));
    }

    chassis_utils::getValidChassisPath(
        asyncResp, chassisId,
        std::bind_front(afterChassisValidatedForAstra, asyncResp, chassisId));
}

/**
 * @brief Add SetCPURecoveryMode OEM action to chassis response if supported
 *
 * Checks if the chassis supports CPU recovery mode by looking for the
 * com.nvidia.SetRecoveryMode D-Bus interface and adds the OEM action
 * to the chassis response.
 *
 * @param asyncResp Async response object
 * @param chassisId Target chassis identifier
 */
inline void addCpuRecoveryModeAction(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisId)
{
    if (chassisId != BMCWEB_PLATFORM_CHASSIS_NAME)
    {
        return;
    }

    constexpr std::array<std::string_view, 1> recoveryInterfaces = {
        "com.nvidia.SetRecoveryMode"};
    const std::string chassisObjPath =
        "/xyz/openbmc_project/inventory/system/chassis/" + chassisId;

    dbus::utility::getDbusObject(
        chassisObjPath, recoveryInterfaces,
        [asyncResp,
         chassisId](const boost::system::error_code& ecRecovery,
                    const dbus::utility::MapperGetObject& mapperResponse) {
            if (ecRecovery || mapperResponse.empty())
            {
                return;
            }

            asyncResp->res.jsonValue["Actions"]["Oem"]
                                    ["#NvidiaChassis.SetCPURecoveryMode"]
                                    ["target"] = boost::urls::format(
                "/redfish/v1/Chassis/{}/Actions/Oem/NvidiaChassis.SetCPURecoveryMode",
                chassisId);
        });
}

/**
 * @brief Callback for SetRecoveryMode D-Bus method call
 *
 * @param asyncResp Async response object
 * @param ec Error code from D-Bus call
 */
inline void handleSetRecoveryModeResponse(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const boost::system::error_code& ec)
{
    if (ec)
    {
        BMCWEB_LOG_ERROR("SetCPURecoveryMode D-Bus call failed: {}", ec);
        messages::internalError(asyncResp->res);
        return;
    }
    messages::success(asyncResp->res);
}

/**
 * @brief Invoke SetRecoveryMode on the discovered service
 *
 * @param asyncResp Async response object
 * @param service D-Bus service name
 * @param chassisObjPath Chassis object path
 */
inline void invokeSetRecoveryMode(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& service, const std::string& chassisObjPath)
{
    constexpr std::string_view recoveryInterface = "com.nvidia.SetRecoveryMode";
    constexpr std::string_view recoveryMethod = "SetRecoveryMode";

    dbus::utility::async_method_call(
        asyncResp,
        [asyncResp](const boost::system::error_code& ec) {
            handleSetRecoveryModeResponse(asyncResp, ec);
        },
        service, chassisObjPath, std::string(recoveryInterface),
        std::string(recoveryMethod));
}

} // namespace nvidia_chassis

/**
 * @brief POST handler for CPU recovery mode action
 *
 * Forces all CPUs within the chassis into USB RCM recovery mode.
 * This is a chassis-level action that triggers recovery for all CPUs
 * at once via GPIO sequence.
 *
 * Uses D-Bus interface: com.nvidia.SetRecoveryMode
 * Method: SetRecoveryMode() - void method, throws exception on failure
 *
 * Exit from recovery mode is done via power cycle.
 *
 * @param app       Crow application
 * @param req       HTTP request
 * @param asyncResp Async response object
 * @param chassisId Target chassis identifier
 */
inline void handleChassisSetCPURecoveryModePost(
    App& app, const crow::Request& req,
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisId)
{
    if (!redfish::setUpRedfishRoute(app, req, asyncResp))
    {
        return;
    }

    // SetCPURecoveryMode accepts only empty body or empty JSON object {}; fail
    // if any parameters or other JSON is given.
    if (!json_util::requireEmptyOrEmptyJsonObject(
            asyncResp->res, req.body(), "NvidiaChassis.SetCPURecoveryMode"))
    {
        return;
    }

    if (chassisId != BMCWEB_PLATFORM_CHASSIS_NAME)
    {
        messages::internalError(asyncResp->res);
        return;
    }

    BMCWEB_LOG_DEBUG("SetCPURecoveryMode POST request for: {}", chassisId);

    constexpr std::string_view recoveryInterface = "com.nvidia.SetRecoveryMode";

    const std::string chassisObjPath =
        "/xyz/openbmc_project/inventory/system/chassis/" + chassisId;

    dbus::utility::getDbusObject(
        chassisObjPath, std::array<std::string_view, 1>{recoveryInterface},
        [asyncResp,
         chassisObjPath](const boost::system::error_code& ec,
                         const dbus::utility::MapperGetObject& object) {
            if (ec)
            {
                BMCWEB_LOG_ERROR("GetDbusObject failed for SetRecoveryMode: {}",
                                 ec);
                messages::internalError(asyncResp->res);
                return;
            }

            if (object.empty())
            {
                BMCWEB_LOG_ERROR(
                    "SetRecoveryMode interface not found on chassis");
                messages::internalError(asyncResp->res);
                return;
            }
            if (object.size() != 1)
            {
                BMCWEB_LOG_ERROR("SetRecoveryMode mapper response size {}",
                                 object.size());
                messages::internalError(asyncResp->res);
                return;
            }

            const std::string& service = object.begin()->first;
            nvidia_chassis::invokeSetRecoveryMode(asyncResp, service,
                                                  chassisObjPath);
        });
}

/**
 * @brief Registers Redfish route for CPU recovery mode action
 *
 * Route: POST
 * /redfish/v1/Chassis/{ChassisId}/Actions/Oem/NvidiaChassis.SetCPURecoveryMode/
 *
 * Enables forcing all CPUs within a chassis into recovery mode.
 * Only available for chassis with CPU recovery support configured
 * in Entity Manager (USBRCMRecovery type with ChassisName).
 */
inline void requestRoutesChassisSetCPURecoveryMode(App& app)
{
    BMCWEB_ROUTE(
        app,
        "/redfish/v1/Chassis/<str>/Actions/Oem/NvidiaChassis.SetCPURecoveryMode/")
        .privileges(redfish::privileges::postChassis)
        .methods(boost::beast::http::verb::post)(std::bind_front(
            handleChassisSetCPURecoveryModePost, std::ref(app)));
}

} // namespace redfish
