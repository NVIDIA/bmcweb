#pragma once
#include "bmcweb_config.h"

#include "async_resp.hpp"
#include "dbus_singleton.hpp"
#include "dbus_utility.hpp"
#include "error_messages.hpp"
#include "generated/enums/resource.hpp"

#include <boost/url/format.hpp>
#include <sdbusplus/message/native_types.hpp>
#include <utils/chassis_utils.hpp>
#include <utils/nvidia_chassis_util.hpp>

#include <array>
#include <cerrno>
#include <chrono>
#include <exception>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>
namespace redfish
{
namespace nvidia_sensor_utils
{

namespace details
{

template <typename Value>
class TtlCache
{
  public:
    using Clock = std::chrono::steady_clock;
    using TimePoint = Clock::time_point;

    explicit TtlCache(std::chrono::seconds ttlIn) : ttl(ttlIn) {}

    std::optional<Value> get(const std::string& key,
                             TimePoint now = Clock::now())
    {
        auto entry = entries.find(key);
        if (entry == entries.end())
        {
            return std::nullopt;
        }
        if (now >= entry->second.expiresAt)
        {
            entries.erase(entry);
            return std::nullopt;
        }
        return entry->second.value;
    }

    void insert(std::string key, Value value, TimePoint now = Clock::now())
    {
        if (!nextCleanup || now >= *nextCleanup)
        {
            std::erase_if(entries, [now](const auto& item) {
                return now >= item.second.expiresAt;
            });
            nextCleanup = now + ttl;
        }
        entries.insert_or_assign(std::move(key),
                                 Entry{std::move(value), now + ttl});
    }

    template <typename Predicate>
    void eraseIf(const std::string& key, Predicate predicate)
    {
        auto entry = entries.find(key);
        if (entry != entries.end() && predicate(entry->second.value))
        {
            entries.erase(entry);
        }
    }

    void clear()
    {
        entries.clear();
        nextCleanup.reset();
    }

  private:
    struct Entry
    {
        Value value;
        TimePoint expiresAt;
    };

    std::chrono::seconds ttl;
    std::unordered_map<std::string, Entry> entries;
    std::optional<TimePoint> nextCleanup;
};

} // namespace details

struct SensorPathCacheValue
{
    std::string service;
    std::string path;
    std::vector<std::string> interfaces;
};

struct RelatedItemCacheValue
{
    std::optional<nlohmann::json> relatedItem;
};

// Sensor paths and RelatedItem data change rarely; keep them for an hour.
constexpr std::chrono::seconds sensorCacheTtl{std::chrono::hours(1)};

inline details::TtlCache<SensorPathCacheValue>& getSensorPathCache()
{
    static details::TtlCache<SensorPathCacheValue> cache(sensorCacheTtl);
    return cache;
}

inline details::TtlCache<RelatedItemCacheValue>& getRelatedItemCache()
{
    static details::TtlCache<RelatedItemCacheValue> cache(sensorCacheTtl);
    return cache;
}

inline void invalidateSensorPathCache(const std::string& cacheKey,
                                      const std::string& sensorPath,
                                      const std::string& service)
{
    getSensorPathCache().eraseIf(
        cacheKey, [&sensorPath, &service](const SensorPathCacheValue& value) {
            return value.path == sensorPath && value.service == service;
        });
}

inline std::string makeSensorPathCacheKey(const std::string& chassisId,
                                          const std::string& sensorId)
{
    std::string key;
    key.reserve(chassisId.size() + sensorId.size() + 1);
    key.append(chassisId);
    key.push_back('\n');
    key.append(sensorId);
    return key;
}

// Each asynchronous related-item lookup keeps a copy of this token.  The last
// callback to release it stores the complete RelatedItem value in the cache.
class RelatedItemCacheCollector
{
  public:
    RelatedItemCacheCollector(std::shared_ptr<bmcweb::AsyncResp> asyncRespIn,
                              std::string sensorPathIn) :
        asyncResp(std::move(asyncRespIn)), sensorPath(std::move(sensorPathIn))
    {}

    ~RelatedItemCacheCollector()
    {
        try
        {
            RelatedItemCacheValue value;
            auto relatedItem = asyncResp->res.jsonValue.find("RelatedItem");
            if (relatedItem != asyncResp->res.jsonValue.end())
            {
                value.relatedItem = *relatedItem;
            }
            getRelatedItemCache().insert(sensorPath, std::move(value));
        }
        catch (const std::exception& e)
        {
            BMCWEB_LOG_ERROR("Failed to cache sensor RelatedItem data: {}",
                             e.what());
        }
    }

    RelatedItemCacheCollector(const RelatedItemCacheCollector&) = delete;
    RelatedItemCacheCollector& operator=(const RelatedItemCacheCollector&) =
        delete;
    RelatedItemCacheCollector(RelatedItemCacheCollector&&) = delete;
    RelatedItemCacheCollector& operator=(RelatedItemCacheCollector&&) = delete;

  private:
    std::shared_ptr<bmcweb::AsyncResp> asyncResp;
    std::string sensorPath;
};

inline void defaultSystemURI(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp)
{
    nlohmann::json& itemsArray = asyncResp->res.jsonValue["RelatedItem"];
    itemsArray.push_back(
        {{"@odata.id", std::format("/redfish/v1/Systems/{}",
                                   BMCWEB_REDFISH_SYSTEM_URI_NAME)}});
}

inline void handleChassisRedfishURL(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const sdbusplus::message::object_path& chassisPath,
    const std::shared_ptr<RelatedItemCacheCollector>& cacheCollector = nullptr)
{
    chassis_utils::getRedfishURL(chassisPath.str, [asyncResp, cacheCollector](
                                                      const bool& status,
                                                      const std::string& url) {
        nlohmann::json& itemsArray = asyncResp->res.jsonValue["RelatedItem"];
        if (!status)
        {
            defaultSystemURI(asyncResp);
            return;
        }
        itemsArray.push_back({nlohmann::json::array({"@odata.id", url})});
    });
}

inline void populateRelatedNetworkAdapterData(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& objPath,
    const std::shared_ptr<RelatedItemCacheCollector>& cacheCollector = nullptr)
{
    // get parent of the network adapter to construct the URI
    dbus::utility::findAssociations(
        objPath + "/parent_chassis",
        [asyncResp, objPath,
         cacheCollector](const boost::system::error_code ec,
                         const std::vector<std::string>& resp) {
            if (ec)
            {
                // default
                defaultSystemURI(asyncResp);
                return;
            }

            nlohmann::json& itemsArray =
                asyncResp->res.jsonValue["RelatedItem"];
            for (const std::string& chassisPath : resp)
            {
                sdbusplus::message::object_path adapterPath(objPath);
                std::string adapterId = adapterPath.filename();
                sdbusplus::message::object_path objectPath(chassisPath);
                std::string chassisId = objectPath.filename();
                std::string adapterURI =
                    std::format("/redfish/v1/Chassis/{}/NetworkAdapters/{}",
                                chassisId, adapterId);
                itemsArray.push_back({{"@odata.id", adapterURI}});
            }
        });
}

inline void getRelatedNetworkAdapterData(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& objPath,
    const std::shared_ptr<RelatedItemCacheCollector>& cacheCollector = nullptr)
{
    BMCWEB_LOG_DEBUG("Sensor get related network adapter item");

    // Check chassis link
    dbus::utility::getProperty<std::vector<std::string>>(
        "xyz.openbmc_project.ObjectMapper", objPath + "/chassis",
        "xyz.openbmc_project.Association", "endpoints",
        [asyncResp, objPath,
         cacheCollector](const boost::system::error_code ec,
                         const std::vector<std::string>& resp) {
            if (ec)
            {
                // If chassis link fails, fallback to default system URI
                defaultSystemURI(asyncResp);
                return;
            }

            for (const std::string& chassisPath : resp)
            {
                sdbusplus::message::object_path objectPath(chassisPath);
                const std::string chassisId = objectPath.filename();

                // Now check the network adapter link
                dbus::utility::getProperty<std::vector<std::string>>(
                    "xyz.openbmc_project.ObjectMapper",
                    objPath + "/network_adapter",
                    "xyz.openbmc_project.Association", "endpoints",
                    [asyncResp, chassisId, objectPath,
                     cacheCollector](const boost::system::error_code ec1,
                                     const std::vector<std::string>& resp1) {
                        if (ec1)
                        {
                            // If network adapter call fails,
                            // ensure to pick up the resource from Chassis
                            // interface
                            nvidia_chassis_utils::getChassisRelatedItem(
                                asyncResp, objectPath, chassisId,
                                [cacheCollector](
                                    const std::shared_ptr<bmcweb::AsyncResp>&
                                        response,
                                    const sdbusplus::message::object_path& path) {
                                    handleChassisRedfishURL(response, path,
                                                            cacheCollector);
                                });
                            return;
                        }

                        for (const std::string& adapterPath : resp1)
                        {
                            populateRelatedNetworkAdapterData(
                                asyncResp, adapterPath, cacheCollector);
                        }
                    });
            }
        });
}

inline void getRelatedTransceiverData(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& objPath,
    const std::shared_ptr<RelatedItemCacheCollector>& cacheCollector)
{
    if constexpr (!(BMCWEB_NVIDIA_FPGA_TELEMETRY &&
                    BMCWEB_NVIDIA_OEM_PROPERTIES))
    {
        getRelatedNetworkAdapterData(asyncResp, objPath, cacheCollector);
        return;
    }
    // A transceiver is addressed under the chassis it is associated with:
    // Chassis/<chassis>/Oem/Nvidia/Transceivers/<transceiver>.
    dbus::utility::getProperty<std::vector<std::string>>(
        "xyz.openbmc_project.ObjectMapper", objPath + "/transceiver",
        "xyz.openbmc_project.Association", "endpoints",
        [asyncResp, objPath, cacheCollector](const boost::system::error_code& ec,
                             const std::vector<std::string>& resp) {
            if (ec || resp.empty())
            {
                getRelatedNetworkAdapterData(asyncResp, objPath, cacheCollector);
                return;
            }
            for (const std::string& transceiverPath : resp)
            {
                dbus::utility::getProperty<std::vector<std::string>>(
                    "xyz.openbmc_project.ObjectMapper",
                    transceiverPath + "/chassis",
                    "xyz.openbmc_project.Association", "endpoints",
                    [asyncResp, transceiverPath, cacheCollector](
                        const boost::system::error_code& ec1,
                        const std::vector<std::string>& chassisPaths) {
                        static_cast<void>(cacheCollector);
                        if (ec1 || chassisPaths.empty())
                        {
                            return;
                        }
                        const std::string chassisId =
                            sdbusplus::message::object_path(
                                chassisPaths.front())
                                .filename();
                        const std::string transceiverId =
                            sdbusplus::message::object_path(transceiverPath)
                                .filename();
                        asyncResp->res.jsonValue["RelatedItem"].push_back(
                            {{"@odata.id",
                              std::format(
                                  "/redfish/v1/Chassis/{}/Oem/Nvidia/Transceivers/{}",
                                  chassisId, transceiverId)}});
                    });
            }
        });
}

inline void getRelatedMemoryData(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& objPath,
    const std::shared_ptr<RelatedItemCacheCollector>& cacheCollector)
{
    dbus::utility::getProperty<std::vector<std::string>>(
        "xyz.openbmc_project.ObjectMapper", objPath + "/memory",
        "xyz.openbmc_project.Association", "endpoints",
        [asyncResp, objPath, cacheCollector](const boost::system::error_code& ec,
                             const std::vector<std::string>& resp) {
            if (ec || resp.empty())
            {
                getRelatedTransceiverData(asyncResp, objPath, cacheCollector);
                return;
            }
            nlohmann::json& itemsArray =
                asyncResp->res.jsonValue["RelatedItem"];
            for (const std::string& memoryPath : resp)
            {
                itemsArray.push_back(
                    {{"@odata.id",
                      std::format("/redfish/v1/Systems/{}/Memory/{}",
                                  BMCWEB_REDFISH_SYSTEM_URI_NAME,
                                  sdbusplus::message::object_path(memoryPath)
                                      .filename())}});
            }
        });
}

// Outstanding "powering" lookups for the power supplies of one sensor.
struct PowerSupplyLookup
{
    size_t pending = 0;
    bool found = false;
    bool baseboard = false;
};

inline void afterGetPowerSupplyChassis(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& objPath,
    const std::shared_ptr<RelatedItemCacheCollector>& cacheCollector, const std::string& psuPath,
    const std::shared_ptr<PowerSupplyLookup>& lookup,
    const std::string& chassisPath, const boost::system::error_code& ec,
    const dbus::utility::MapperGetObject& bmcObject)
{
    if (!chassisPath.empty())
    {
        const std::string chassisId =
            sdbusplus::message::object_path(chassisPath).filename();
        if (!ec && !bmcObject.empty())
        {
            lookup->found = true;
            asyncResp->res.jsonValue["RelatedItem"].push_back(
                {{"@odata.id",
                  boost::urls::format(
                      "/redfish/v1/Chassis/{}/PowerSubsystem/PowerSupplies/{}",
                      chassisId,
                      sdbusplus::message::object_path(psuPath).filename())
                      .buffer()}});
        }
        else
        {
            lookup->baseboard = true;
        }
    }
    if (--lookup->pending != 0 || lookup->found)
    {
        return;
    }
    if (lookup->baseboard)
    {
        defaultSystemURI(asyncResp);
        return;
    }
    getRelatedMemoryData(asyncResp, objPath, cacheCollector);
}

inline void afterGetPowerSupplies(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& objPath,
    const std::shared_ptr<RelatedItemCacheCollector>& cacheCollector, const boost::system::error_code& ec,
    const dbus::utility::MapperEndPoints& psuPaths)
{
    if (ec || psuPaths.empty())
    {
        getRelatedMemoryData(asyncResp, objPath, cacheCollector);
        return;
    }
    auto lookup = std::make_shared<PowerSupplyLookup>();
    lookup->pending = psuPaths.size();
    for (const std::string& psuPath : psuPaths)
    {
        dbus::utility::getAssociationEndPoints(
            psuPath + "/powering",
            [asyncResp, objPath, cacheCollector, psuPath,
             lookup](const boost::system::error_code& poweringEc,
                     const dbus::utility::MapperEndPoints& chassisPaths) {
                if (poweringEc || chassisPaths.empty())
                {
                    afterGetPowerSupplyChassis(asyncResp, objPath,
                                               cacheCollector, psuPath, lookup,
                                               "", poweringEc, {});
                    return;
                }
                constexpr std::array<std::string_view, 1> interfaces = {
                    chassis_utils::bmcInvInterf};
                dbus::utility::getDbusObject(
                    chassisPaths.front(), interfaces,
                    std::bind_front(afterGetPowerSupplyChassis, asyncResp,
                                    objPath, cacheCollector, psuPath, lookup,
                                    chassisPaths.front()));
            });
    }
}

// On LP30 (nvidia-fpga-telemetry builds) a sensor on a power supply or
// voltage regulator relates to that PowerSupply. The PowerSupply is served
// under the chassis at its "powering" endpoint, the reverse of the
// "powered_by" association that the chassis PowerSupplies collection is built
// from. When no PowerSupply resolves, and on other builds, the memory,
// transceiver and chassis checks run as before.
inline void getRelatedPowerSupplyData(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& objPath,
    const std::shared_ptr<RelatedItemCacheCollector>& cacheCollector)
{
    if constexpr (!BMCWEB_NVIDIA_FPGA_TELEMETRY)
    {
        getRelatedMemoryData(asyncResp, objPath, cacheCollector);
        return;
    }
    dbus::utility::getAssociationEndPoints(
        objPath + "/power_supply",
        std::bind_front(afterGetPowerSupplies, asyncResp, objPath,
                        cacheCollector));
}

inline void addFabricSwitchRelatedItems(
    nlohmann::json& itemsArray, const std::vector<std::string>& fabricPaths,
    const std::vector<std::string>& switchPaths)
{
    for (const std::string& fabricPath : fabricPaths)
    {
        sdbusplus::message::object_path fabricObjectPath(fabricPath);
        const std::string fabricId = fabricObjectPath.filename();
        for (const std::string& switchPath : switchPaths)
        {
            sdbusplus::message::object_path switchObjectPath(switchPath);
            const std::string switchId = switchObjectPath.filename();
            std::string switchURI =
                boost::urls::format("/redfish/v1/Fabrics/{}/Switches/{}",
                                    fabricId, switchId)
                    .buffer();
            itemsArray.push_back({{"@odata.id", switchURI}});
        }
    }
}

inline void getRelatedItemData(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& objPath)
{
    BMCWEB_LOG_DEBUG("Sensor get related item");

    std::optional<RelatedItemCacheValue> cached =
        getRelatedItemCache().get(objPath);
    if (cached)
    {
        BMCWEB_LOG_DEBUG("Sensor RelatedItem cache hit for {}", objPath);
        if (cached->relatedItem)
        {
            asyncResp->res.jsonValue["RelatedItem"] = *cached->relatedItem;
        }
        return;
    }
    BMCWEB_LOG_DEBUG("Sensor RelatedItem cache miss for {}", objPath);
    auto cacheCollector =
        std::make_shared<RelatedItemCacheCollector>(asyncResp, objPath);

    // Check fabric switch link
    dbus::utility::getProperty<std::vector<std::string>>(
        "xyz.openbmc_project.ObjectMapper", objPath + "/fabric",
        "xyz.openbmc_project.Association", "endpoints",
        [asyncResp, objPath,
         cacheCollector](const boost::system::error_code& ec,
                         const std::vector<std::string>& resp) {
            if (ec)
            {
                // Check processor link
                dbus::utility::getProperty<std::vector<std::string>>(
                    "xyz.openbmc_project.ObjectMapper", objPath + "/processor",
                    "xyz.openbmc_project.Association", "endpoints",
                    [asyncResp, objPath,
                     cacheCollector](const boost::system::error_code& ec1,
                                     const std::vector<std::string>& resp1) {
                        nlohmann::json& itemsArray1 =
                            asyncResp->res.jsonValue["RelatedItem"];
                        if (ec1)
                        {
                            // Power supply, memory, transceiver and network
                            // adapter related items when the processor check
                            // fails
                            nvidia_sensor_utils::getRelatedPowerSupplyData(
                                asyncResp, objPath, cacheCollector);
                            return;
                        }
                        for (const std::string& processorPath : resp1)
                        {
                            sdbusplus::message::object_path objectPath(
                                processorPath);
                            std::string processorId = objectPath.filename();
                            std::string processorURI = std::format(
                                "/redfish/v1/Systems/{}/Processors/{}",
                                BMCWEB_REDFISH_SYSTEM_URI_NAME, processorId);
                            itemsArray1.push_back(
                                {{"@odata.id", processorURI}});
                        }
                    });
                return;
            }
            if (resp.empty())
            {
                return;
            }
            dbus::utility::getProperty<std::vector<std::string>>(
                "xyz.openbmc_project.ObjectMapper", objPath + "/switch",
                "xyz.openbmc_project.Association", "endpoints",
                [asyncResp, fabricPaths = resp,
                 cacheCollector](const boost::system::error_code& ec1,
                                 const std::vector<std::string>& resp1) {
                    if (ec1)
                    {
                        return; // no switch = no failures
                    }

                    nlohmann::json& itemsArray =
                        asyncResp->res.jsonValue["RelatedItem"];
                    addFabricSwitchRelatedItems(itemsArray, fabricPaths, resp1);
                });
        });
}

inline const char* toImplementation(const std::string& implementation)
{
    if (implementation ==
        "xyz.openbmc_project.Sensor.Type.ImplementationType.PhysicalSensor")
    {
        return "PhysicalSensor";
    }
    if (implementation ==
        "xyz.openbmc_project.Sensor.Type.ImplementationType.Synthesized")
    {
        return "Synthesized";
    }
    if (implementation ==
        "xyz.openbmc_project.Sensor.Type.ImplementationType.Reported")
    {
        return "Reported";
    }

    return "";
}

inline const char* toReadingBasis(const std::string& readingBasis)
{
    if (readingBasis ==
        "xyz.openbmc_project.Sensor.ReadingBasis.ReadingBasisType.Headroom")
    {
        return "Headroom";
    }

    return "";
}

inline std::string getSensorId(std::string_view sensorName,
                               [[maybe_unused]] std::string_view sensorType)
{
    return std::format("{}", sensorName);
}

inline void setThresholdReadingProperty(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const double readingValue, const std::string& interfaceName,
    const std::string& propertyName, const std::string& serviceName,
    const std::string& objectPath)
{
    dbus::utility::setProperty(
        serviceName, objectPath, interfaceName, propertyName, readingValue,
        [asyncResp, serviceName, objectPath, interfaceName,
         propertyName](const boost::system::error_code& ec) {
            if (ec)
            {
                messages::internalError(asyncResp->res);
                return;
            }
            messages::success(asyncResp->res);
        });
}

inline void processSensorThresholdValues(
    const crow::Request& req,
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& serviceName, const std::string& objectPath)
{
    std::optional<nlohmann::json> thresholdsObj;

    if (!json_util::readJsonAction(req, asyncResp->res, "Thresholds",
                                   thresholdsObj))
    {
        return;
    }
    if (thresholdsObj)
    {
        std::optional<nlohmann::json> lowerCritical;
        std::optional<nlohmann::json> upperCritical;
        std::optional<nlohmann::json> upperCaution;
        std::optional<nlohmann::json> lowerCaution;

        if (!redfish::json_util::readJson(
                *thresholdsObj, asyncResp->res, "LowerCritical", lowerCritical,
                "UpperCritical", upperCritical, "UpperCaution", upperCaution,
                "LowerCaution", lowerCaution))
        {
            return;
        }
        if (lowerCritical)
        {
            std::optional<double> readingValue;
            if (redfish::json_util::readJson(*lowerCritical, asyncResp->res,
                                             "Reading", readingValue))
            {
                if (readingValue)
                {
                    nvidia_sensor_utils::setThresholdReadingProperty(
                        asyncResp, *readingValue,
                        "xyz.openbmc_project.Sensor.Threshold.Critical",
                        "CriticalLow", serviceName, objectPath);
                }
            }
        }
        if (upperCritical)
        {
            std::optional<double> readingValue;
            if (redfish::json_util::readJson(*upperCritical, asyncResp->res,
                                             "Reading", readingValue))
            {
                if (readingValue)
                {
                    nvidia_sensor_utils::setThresholdReadingProperty(
                        asyncResp, *readingValue,
                        "xyz.openbmc_project.Sensor.Threshold.Critical",
                        "CriticalHigh", serviceName, objectPath);
                }
            }
        }
        if (upperCaution)
        {
            std::optional<double> readingValue;
            if (redfish::json_util::readJson(*upperCaution, asyncResp->res,
                                             "Reading", readingValue))
            {
                if (readingValue)
                {
                    nvidia_sensor_utils::setThresholdReadingProperty(
                        asyncResp, *readingValue,
                        "xyz.openbmc_project.Sensor.Threshold.Warning",
                        "WarningHigh", serviceName, objectPath);
                }
            }
        }
        if (lowerCaution)
        {
            std::optional<double> readingValue;
            if (redfish::json_util::readJson(*lowerCaution, asyncResp->res,
                                             "Reading", readingValue))
            {
                if (readingValue)
                {
                    nvidia_sensor_utils::setThresholdReadingProperty(
                        asyncResp, *readingValue,
                        "xyz.openbmc_project.Sensor.Threshold.Warning",
                        "WarningLow", serviceName, objectPath);
                }
            }
        }
    }
}

inline void processAsyncSensorThresholdValues(
    const crow::Request& req,
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& serviceName, const std::string& objectPath)
{
    std::optional<double> maxAllowableOperatingValue;
    std::optional<double> minAllowableOperatingValue;
    std::optional<nlohmann::json> thresholdsObj;

    // Read MaxAllowableOperatingValue and MinAllowableOperatingValue
    if (!json_util::readJsonAction(
            req, asyncResp->res, "MaxAllowableOperatingValue",
            maxAllowableOperatingValue, "MinAllowableOperatingValue",
            minAllowableOperatingValue, "Thresholds", thresholdsObj))
    {
        return;
    }

    std::vector<std::tuple<std::string, std::variant<bool, uint32_t, double>>>
        properties;
    std::string propertyName;
    std::string interfaceName;

    if (maxAllowableOperatingValue)
    {
        BMCWEB_LOG_DEBUG("MaxAllowableOperatingValue: {}",
                         *maxAllowableOperatingValue);
        propertyName = "MaxAllowableValue";
        properties.emplace_back(propertyName, *maxAllowableOperatingValue);
        interfaceName = "xyz.openbmc_project.Sensor.Value";
    }

    if (minAllowableOperatingValue)
    {
        BMCWEB_LOG_DEBUG("MinAllowableOperatingValue: {}",
                         *minAllowableOperatingValue);
        propertyName = "MinAllowableValue";
        properties.emplace_back(propertyName, *minAllowableOperatingValue);
        interfaceName = "xyz.openbmc_project.Sensor.Value";
    }

    if (thresholdsObj)
    {
        std::optional<nlohmann::json> lowerCritical;

        if (!redfish::json_util::readJson(*thresholdsObj, asyncResp->res,
                                          "LowerCritical", lowerCritical))
        {
            return;
        }

        if (lowerCritical)
        {
            std::optional<double> readingValue;
            if (redfish::json_util::readJson(*lowerCritical, asyncResp->res,
                                             "Reading", readingValue))
            {
                if (readingValue)
                {
                    BMCWEB_LOG_DEBUG("Thresholds.LowerCritical.Reading: {}",
                                     *readingValue);
                    propertyName = "CriticalLow";
                    properties.emplace_back(propertyName, *readingValue);
                    interfaceName =
                        "xyz.openbmc_project.Sensor.Threshold.Critical";
                }
            }
        }
    }
    if (properties.empty())
    {
        BMCWEB_LOG_ERROR("Patch properties not found");
        messages::propertyMissing(asyncResp->res,
                                  "Threshold patchable properties not found");
        return;
    }

    BMCWEB_LOG_DEBUG("Performing Patch using Set Async Method Call for {}",
                     propertyName);

    nvidia_async_operation_utils::doGenericSetAsyncAndGatherResult(
        asyncResp, std::chrono::seconds(60), serviceName, objectPath,
        interfaceName, propertyName,
        std::variant<std::vector<
            std::tuple<std::string, std::variant<bool, uint32_t, double>>>>(
            properties),
        nvidia_async_operation_utils::PatchThresholdCallback{asyncResp});
}

inline void findSensorServiceAndPathInChassis(
    const std::string& chassisId, const std::string& sensorId,
    std::function<void(const boost::system::error_code& ec, bool chassisFound,
                       std::optional<std::tuple<std::string, std::string,
                                                std::vector<std::string>>>)>&&
        callback)
{
    std::optional<SensorPathCacheValue> cached =
        getSensorPathCache().get(makeSensorPathCacheKey(chassisId, sensorId));
    if (cached)
    {
        BMCWEB_LOG_DEBUG("Sensor path cache hit for chassis {} sensor {}",
                         chassisId, sensorId);
        callback({}, true,
                 std::make_tuple(cached->service, cached->path,
                                 cached->interfaces));
        return;
    }
    BMCWEB_LOG_DEBUG("Sensor path cache miss for chassis {} sensor {}",
                     chassisId, sensorId);

    dbus::utility::getSubTreePaths(
        "/xyz/openbmc_project/inventory", 0,
        std::array<std::string_view, 1>{
            "xyz.openbmc_project.Inventory.Item.Chassis"},
        [chassisId, sensorId, callback = std::move(callback)](
            const boost::system::error_code& ec,
            const dbus::utility::MapperGetSubTreePathsResponse&
                chassisPaths) mutable {
            if (ec)
            {
                callback(ec, false, std::nullopt);
                return;
            }

            bool chassisFound = false;
            for (const std::string& obj : chassisPaths)
            {
                if (obj.ends_with(chassisId))
                {
                    chassisFound = true;
                    break;
                }
            }
            if (!chassisFound)
            {
                callback({}, false, std::nullopt);
                return;
            }

            dbus::utility::getSubTree(
                "/xyz/openbmc_project/sensors", 2,
                std::array<std::string_view, 1>{
                    "xyz.openbmc_project.Sensor.Value"},
                [chassisId, sensorId, callback = std::move(callback)](
                    const boost::system::error_code& ec2,
                    const dbus::utility::MapperGetSubTreeResponse&
                        subtree) mutable {
                    if (ec2)
                    {
                        callback(ec2, true, std::nullopt);
                        return;
                    }

                    auto sensorIt = std::find_if(
                        subtree.begin(), subtree.end(),
                        [&sensorId](const auto& subtreeObj) {
                            return subtreeObj.first.find(sensorId) !=
                                   std::string::npos;
                        });

                    if (sensorIt != subtree.end() && !sensorIt->second.empty())
                    {
                        const auto& service = sensorIt->second.front();
                        getSensorPathCache().insert(
                            makeSensorPathCacheKey(chassisId, sensorId),
                            SensorPathCacheValue{service.first, sensorIt->first,
                                                 service.second});
                        callback({}, true,
                                 std::make_tuple(service.first, sensorIt->first,
                                                 service.second));
                        return;
                    }

                    callback({}, true, std::nullopt);
                });
        });
}

using SensorGetHandler = std::function<void(
    const std::shared_ptr<bmcweb::AsyncResp>&, const std::string&,
    const std::string&, const std::string&)>;

inline void prepareSensorGetResponse(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisId, const std::string& sensorId)
{
    asyncResp->res.jsonValue["@odata.id"] = boost::urls::format(
        "/redfish/v1/Chassis/{}/Sensors/{}", chassisId, sensorId);
    asyncResp->res.jsonValue["Status"]["Health"] = resource::Health::OK;
    if constexpr (!BMCWEB_DISABLE_CONDITIONS_ARRAY)
    {
        asyncResp->res.jsonValue["Status"]["Conditions"] =
            nlohmann::json::array();
    }
}

inline void handleSensorGetUsingPath(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisId, const std::string& sensorId,
    const std::string& sensorPath, const SensorGetHandler& handleSensorResponse)
{
    prepareSensorGetResponse(asyncResp, chassisId, sensorId);

    BMCWEB_LOG_DEBUG("Sensor doGet enter");

    constexpr std::array<std::string_view, 1> interfaces = {
        "xyz.openbmc_project.Sensor.Value"};
    ::dbus::utility::getDbusObject(
        sensorPath, interfaces,
        [asyncResp, chassisId, sensorId, sensorPath, handleSensorResponse](
            const boost::system::error_code& ec,
            const ::dbus::utility::MapperGetObject& subtree) {
            BMCWEB_LOG_DEBUG("respHandler1 enter");
            if (ec == boost::system::errc::io_error)
            {
                BMCWEB_LOG_WARNING("Sensor not found from getSensorPaths");
                messages::resourceNotFound(asyncResp->res, sensorId, "Sensor");
                return;
            }
            if (ec)
            {
                messages::internalError(asyncResp->res);
                BMCWEB_LOG_ERROR(
                    "Sensor getSensorPaths resp_handler: Dbus error {}", ec);
                return;
            }
            if (subtree.size() != 1)
            {
                messages::internalError(asyncResp->res);
                return;
            }

            const auto& [service, mapperInterfaces] = *subtree.begin();
            std::string cacheKey = makeSensorPathCacheKey(chassisId, sensorId);
            getSensorPathCache().insert(
                cacheKey,
                SensorPathCacheValue{service, sensorPath, mapperInterfaces});
            handleSensorResponse(asyncResp, sensorPath, service, cacheKey);
            BMCWEB_LOG_DEBUG("respHandler1 exit");
        });
}

inline void handleChassisSensorMatch(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisId, const std::string& sensorId,
    const std::string& sensorPath, const SensorGetHandler& handleSensorResponse)
{
    nvidia_sensor_utils::handleSensorGetUsingPath(
        asyncResp, chassisId, sensorId, sensorPath, handleSensorResponse);
    // Add related item data
    nvidia_sensor_utils::getRelatedItemData(asyncResp, sensorPath);
}

inline void afterGetAllChassisSensors(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& sensorName, const std::string& chassisId,
    const SensorGetHandler& handleSensorResponse,
    const boost::system::error_code& ec,
    const std::vector<std::string>& variantEndpoints)
{
    if (ec)
    {
        if (ec.value() == EBADR)
        {
            messages::resourceNotFound(asyncResp->res, "Sensor", sensorName);
            return;
        }
        BMCWEB_LOG_ERROR("getAllChassisSensors DBUS error: {}", ec);
        messages::internalError(asyncResp->res);
        return;
    }

    for (const std::string& sensorPath : variantEndpoints)
    {
        sdbusplus::message::object_path path(sensorPath);
        const std::string& sensorId = path.filename();
        if (sensorId.empty())
        {
            BMCWEB_LOG_ERROR("Failed to find '/' in {}", sensorPath);
            continue;
        }
        if (sensorId != sensorName)
        {
            continue;
        }

        handleChassisSensorMatch(asyncResp, chassisId, sensorId, sensorPath,
                                 handleSensorResponse);
        return;
    }
    messages::resourceNotFound(asyncResp->res, "Sensor", sensorName);
}

inline void getChassisSensors(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisId, const std::string& chassisPath,
    const std::string& sensorName, const SensorGetHandler& handleSensorResponse)
{
    // Find the sensor on the chassis
    dbus::utility::getProperty<std::vector<std::string>>(
        "xyz.openbmc_project.ObjectMapper", chassisPath + "/all_sensors",
        "xyz.openbmc_project.Association", "endpoints",
        std::bind_front(afterGetAllChassisSensors, asyncResp, sensorName,
                        chassisId, handleSensorResponse));
}

inline void handleSensorGetAfterSetup(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisId, const std::string& sensorId,
    const SensorGetHandler& handleSensorResponse)
{
    std::string cacheKey = makeSensorPathCacheKey(chassisId, sensorId);
    std::optional<SensorPathCacheValue> cached =
        getSensorPathCache().get(cacheKey);
    if (cached)
    {
        BMCWEB_LOG_DEBUG("Sensor path cache hit for chassis {} sensor {}",
                         chassisId, sensorId);
        prepareSensorGetResponse(asyncResp, chassisId, sensorId);
        handleSensorResponse(asyncResp, cached->path, cached->service,
                             cacheKey);
        getRelatedItemData(asyncResp, cached->path);
        return;
    }
    BMCWEB_LOG_DEBUG("Sensor path cache miss for chassis {} sensor {}",
                     chassisId, sensorId);

    constexpr std::array<std::string_view, 1> chassisInterface = {
        "xyz.openbmc_project.Inventory.Item.Chassis"};

    auto chassisHandler = [asyncResp, chassisId, sensorId,
                           handleSensorResponse](
                              const boost::system::error_code& ec,
                              const std::vector<std::string>& chassisPaths) {
        if (ec)
        {
            BMCWEB_LOG_ERROR("sensors get chassis handler DBUS error: {}", ec);
            messages::internalError(asyncResp->res);
            return;
        }

        for (const std::string& chassisPath : chassisPaths)
        {
            sdbusplus::message::object_path path(chassisPath);
            const std::string& chassisName = path.filename();
            if (chassisName.empty())
            {
                BMCWEB_LOG_ERROR("Failed to find '/' in {}", chassisPath);
                continue;
            }
            if (chassisName != chassisId)
            {
                continue;
            }

            nvidia_sensor_utils::getChassisSensors(
                asyncResp, chassisId, chassisPath, sensorId,
                handleSensorResponse);
            return;
        }
        messages::resourceNotFound(asyncResp->res, "Chassis", chassisId);
    };

    dbus::utility::getSubTreePaths("/xyz/openbmc_project/inventory", 0,
                                   chassisInterface, chassisHandler);
}

inline void handleSensorPatchAfterSetup(
    const crow::Request& req,
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisId, const std::string& sensorId)
{
    nvidia_sensor_utils::findSensorServiceAndPathInChassis(
        chassisId, sensorId,
        [&req, asyncResp, sensorId, chassisId](
            const boost::system::error_code& ec, bool chassisFound,
            const std::optional<std::tuple<
                std::string, std::string, std::vector<std::string>>>& svcPath) {
            if (ec)
            {
                messages::internalError(asyncResp->res);
                return;
            }
            if (!chassisFound)
            {
                messages::resourceNotFound(asyncResp->res, "#Chassis",
                                           chassisId);
                return;
            }
            if (!svcPath)
            {
                messages::resourceNotFound(asyncResp->res, "Sensor", sensorId);
                return;
            }

            const auto& [serviceName, objectPath, interfaces] = *svcPath;

            if (std::find(interfaces.begin(), interfaces.end(),
                          "com.nvidia.Async.Set") != interfaces.end())
            {
                nvidia_sensor_utils::processAsyncSensorThresholdValues(
                    req, asyncResp, serviceName, objectPath);
            }
            else
            {
                nvidia_sensor_utils::processSensorThresholdValues(
                    req, asyncResp, serviceName, objectPath);
            }
        });
}

/**
 * @brief Adds RelatedItem to one member of an efficiently expanded
 * SensorCollection, as the individual Sensor GET does.
 *
 * getRelatedItemData() writes to the root of the response it is given, so
 * run it against a scratch response and copy the result into the member once
 * the last callback releases it. The scratch response holds the real
 * response, so the real response is not sent before the copy.
 * @param asyncResp   The SensorCollection response.
 * @param memberIndex Index of the expanded member in Members. Members is
 *                    append-only, so the index is stable (names can repeat).
 * @param sensorPath  D-Bus path of the sensor.
 */
inline void addExpandedMemberRelatedItem(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp, size_t memberIndex,
    const std::string& sensorPath)
{
    auto scratch = std::make_shared<bmcweb::AsyncResp>();
    // Runs when the last getRelatedItemData() callback releases scratch. The
    // handler holds asyncResp, so the real response outlives the copy.
    scratch->res.setCompleteRequestHandler(
        [asyncResp, memberIndex](crow::Response& scratchRes) {
            auto relatedIt = scratchRes.jsonValue.find("RelatedItem");
            nlohmann::json& members = asyncResp->res.jsonValue["Members"];
            if (relatedIt != scratchRes.jsonValue.end() && members.is_array() &&
                memberIndex < members.size())
            {
                members[memberIndex]["RelatedItem"] = std::move(*relatedIt);
            }
        });
    getRelatedItemData(scratch, sensorPath);
}

/**
 * @brief Makes the newest member of an efficiently expanded SensorCollection
 * match the individual Sensor GET: empty Status.Conditions and RelatedItem.
 * @param asyncResp   The SensorCollection response.
 * @param sensorPath  D-Bus path of the sensor just appended to Members.
 */
inline void completeExpandedMember(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& sensorPath)
{
    nlohmann::json& members = asyncResp->res.jsonValue["Members"];
    if (!members.is_array() || members.empty())
    {
        return;
    }
    // The caller has just appended this sensor, so it is the last member.
    // Members is append-only, so the index stays valid for the async lookup.
    size_t memberIndex = members.size() - 1;
    if constexpr (!BMCWEB_DISABLE_CONDITIONS_ARRAY)
    {
        members[memberIndex]["Status"]["Conditions"] = nlohmann::json::array();
    }
    addExpandedMemberRelatedItem(asyncResp, memberIndex, sensorPath);
}

} // namespace nvidia_sensor_utils

} // namespace redfish
