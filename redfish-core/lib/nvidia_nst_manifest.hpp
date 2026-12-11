/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES.
 * All rights reserved. SPDX-License-Identifier: Apache-2.0
 *
 * NST sensor manifest and knob manifest views.
 *
 * Two read-only resources under the NST resource of the Manager,
 * /redfish/v1/Managers/<id>/Oem/Nvidia/NST/SensorManifest and
 * /redfish/v1/Managers/<id>/Oem/Nvidia/NST/KnobManifest, the views the
 * NVIDIA Streaming Telemetry (NST) Protocol Specification defines in its
 * draft sections "Sensor Manifest" and "Knob Manifest" (chapter 15): what
 * this Manager's producers stream (sensor types, device schemas, and per
 * device its schema and sensors) and which actuation knobs they offer
 * (per knob: type, device URN, device id, locator index). No property
 * outside the specification is served.
 *
 * Both bodies are composed on every GET from two sources:
 *  - one D-Bus object per registered device, published by the producer
 *    that owns the device (nsmd, pldmd) on its own service, interface
 *    com.nvidia.Telemetry.Nst.Device: SchemaId, DeviceUUIDv8, DeviceId,
 *    SensorIds, SensorPeriods, Knobs. The objects are found by interface
 *    through the object mapper, any service, any path; the objects of all
 *    producers form one device list. No service name and no object path
 *    lives here.
 *  - the static sensor manifest the schema database build installs with
 *    the image (staticManifestPath: SensorTypes and, per schema id, the
 *    DeviceSchema and the sensor rows), which supplies the names, types
 *    and default periods. A missing file gives sensor ids without names
 *    and a warning in the log.
 * The period of a sensor is the one its producer states in SensorPeriods
 * (how often it updates the sensor); the period of the static manifest is
 * served for a sensor whose producer states none.
 * No producer serializes JSON; this layer joins the ids to the catalog
 * rows. The ETag is bmcweb's hash of the body, so it changes when a
 * device, sensor or knob appears or disappears or when a producer states
 * a different period for a sensor, not when streaming is switched on or
 * off.
 *
 * The response shape is built in two functions only, composeSensorManifest
 * and composeKnobManifest, and follows the example bodies of release 1.5.1
 * of the specification (sections 15.4 and 15.5): SensorTypes,
 * DeviceSchemas and Devices are arrays of objects that carry an Id, Knobs
 * is an array. Every array has a fixed order, so the body and its ETag
 * are the same on every GET while nothing changes.
 */
#pragma once

#include "async_resp.hpp"
#include "dbus_utility.hpp"
#include "error_messages.hpp"
#include "logging.hpp"
#include "utils/dbus_utils.hpp"

#include <boost/system/error_code.hpp>
#include <boost/url/format.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace redfish
{
namespace nvidia_nst_manifest
{

constexpr const char* deviceIface = "com.nvidia.Telemetry.Nst.Device";
constexpr std::array<std::string_view, 1> deviceInterfaces = {deviceIface};

// Static sensor manifest installed with the schema database (no meson
// option: the path is fixed by the layout of the schema database package).
constexpr const char* staticManifestPath =
    "/usr/share/nst/schemas/sensor-manifest.static.json";

// The locator index a knob carries when its locator has none.
constexpr uint32_t knobIndexOmitted = 0xFFFFFFFFU;

/** One knob as the Device interface carries it: the knob type, spelled as
 *  the specification's KnobType enumeration, and the locator index. */
using KnobTuple = std::tuple<std::string, uint32_t>;

/** One stated period as the Device interface carries it: the sensor id and
 *  how often the producer updates that sensor, in milliseconds. 0 means
 *  the producer states no period for the sensor. */
using PeriodTuple = std::tuple<int32_t, uint32_t>;

enum class Kind
{
    Sensor,
    Knob
};

inline const char* segmentOf(Kind kind)
{
    return kind == Kind::Sensor ? "SensorManifest" : "KnobManifest";
}

inline const char* odataTypeOf(Kind kind)
{
    return kind == Kind::Sensor ? "#NvidiaNST.v1_0_0.SensorManifest"
                                : "#NvidiaNST.v1_0_0.KnobManifest";
}

inline const char* nameOf(Kind kind)
{
    return kind == Kind::Sensor ? "NST sensor manifest" : "NST knob manifest";
}

/** One device as the mapper returned it and as GetAll filled it. */
struct DeviceInfo
{
    std::string service;  // bus name of the producer serving the object
    std::string path;     // object path on that service
    uint32_t schemaId = 0;
    std::string uuid;     // DeviceUUIDv8
    std::string deviceId; // DeviceId
    std::vector<int32_t> sensorIds;
    std::vector<PeriodTuple> sensorPeriods;
    std::vector<KnobTuple> knobs;
};

/** Read the installed static sensor manifest; an empty object when the
 *  file is absent or is not a JSON object. */
inline nlohmann::json loadStaticManifest(const char* path = staticManifestPath)
{
    std::ifstream in(path);
    if (!in)
    {
        return nlohmann::json::object();
    }
    // bmcweb builds nlohmann without iostream input: read, then parse
    const std::string text((std::istreambuf_iterator<char>(in)),
                           std::istreambuf_iterator<char>());
    nlohmann::json manifest = nlohmann::json::parse(text, nullptr, false);
    return manifest.is_object() ? manifest : nlohmann::json::object();
}

/** The text of a member of the static manifest: a string as it is, a
 *  number as its digits, anything else (or an absent member) empty. */
inline std::string textOf(const nlohmann::json& object, const char* key)
{
    const auto it = object.find(key);
    if (it == object.end())
    {
        return "";
    }
    if (const std::string* text = it->get_ptr<const std::string*>())
    {
        return *text;
    }
    return it->is_number() ? it->dump() : std::string();
}

/** Order of identifiers in the arrays: numeric identifiers first, in
 *  numeric order ("2" before "10"), then the others as text. */
inline bool idLess(const std::string& a, const std::string& b)
{
    const auto numeric = [](const std::string& id) {
        return !id.empty() && std::ranges::all_of(id, [](char c) {
            return c >= '0' && c <= '9';
        });
    };
    const bool an = numeric(a);
    const bool bn = numeric(b);
    if (an && bn && a.size() != b.size())
    {
        return a.size() < b.size();
    }
    if (an != bn)
    {
        return an;
    }
    return a < b;
}

/** The Periodms of a sensor row of the static manifest: an integer from 0
 *  to the largest int64_t as it is; a missing member, another type, a
 *  negative value or one above that range is 0, like a missing period. */
inline int64_t periodOf(const nlohmann::json& sensorRow)
{
    const auto period = sensorRow.find("Periodms");
    if (period == sensorRow.end())
    {
        return 0;
    }
    if (period->is_number_unsigned())
    {
        const uint64_t value = period->get<uint64_t>();
        return value <= static_cast<uint64_t>(
                            std::numeric_limits<int64_t>::max())
                   ? static_cast<int64_t>(value)
                   : int64_t{0};
    }
    if (period->is_number_integer())
    {
        const int64_t value = period->get<int64_t>();
        return value >= 0 ? value : int64_t{0};
    }
    return 0;
}

/**
 * Compose the SensorManifest body (specification 1.5.1, section 15.4):
 *  - SensorTypes: every sensor type of the static manifest, as
 *    {Id, Unit, Type, DataType, Description, Metadata}, ordered by Id;
 *  - DeviceSchemas: every schema a present device uses, as {Id, Name,
 *    Version, Type, Manufacturer, Model, HWRevision}, ordered by Id; Id
 *    is always there, each other member only when the static manifest
 *    has a value for it (a schema it does not know is the Id alone);
 *  - Devices: one entry per DeviceUUIDv8, as {Id, SchemaId, Sensors},
 *    ordered by Id; Sensors holds the rows its SensorIds select, as
 *    {SensorId, SensorTypeId, Periodms, Name, Enabled}, ordered by
 *    SensorId. Periodms is the period the producer states for the sensor
 *    in SensorPeriods; when it states none (no entry, or 0), the period of
 *    the static manifest row.
 * An id the static manifest does not know is listed with the id only, so a
 * mismatch shows rather than hides. Objects that carry the same
 * DeviceUUIDv8 form one entry with the sensors of all of them, a sensor
 * id several of them list once. The order of the devices passed in does
 * not change the result, except that of several objects with one
 * DeviceUUIDv8 the first names the SchemaId and, for a sensor several of
 * them state a period for, the first stated period is served.
 */
inline void composeSensorManifest(const nlohmann::json& staticManifest,
                                  const std::vector<DeviceInfo>& devices,
                                  nlohmann::json& out)
{
    const nlohmann::json empty = nlohmann::json::object();
    const auto objectOf = [&](const char* key) -> const nlohmann::json& {
        const auto it = staticManifest.find(key);
        return it != staticManifest.end() && it->is_object() ? *it : empty;
    };
    const nlohmann::json& types = objectOf("SensorTypes");
    const nlohmann::json& schemas = objectOf("Schemas");

    std::vector<std::string> typeIds;
    for (const auto& [id, type] : types.items())
    {
        typeIds.push_back(id);
    }
    std::ranges::sort(typeIds, idLess);
    out["SensorTypes"] = nlohmann::json::array();
    for (const std::string& id : typeIds)
    {
        const nlohmann::json& type = types[id];
        nlohmann::json o;
        o["Id"] = id;
        o["Unit"] = textOf(type, "Unit");
        o["Type"] = textOf(type, "Type");
        o["DataType"] = textOf(type, "DataType");
        o["Description"] = textOf(type, "Description");
        const auto metadata = type.find("Metadata");
        o["Metadata"] = metadata != type.end() && metadata->is_object()
                            ? *metadata
                            : nlohmann::json::object();
        out["SensorTypes"].push_back(std::move(o));
    }

    // One entry per DeviceUUIDv8, in the order of the identifiers
    struct Entry
    {
        uint32_t schemaId = 0;
        std::vector<int32_t> sensorIds;
        std::map<int32_t, uint32_t> periods; // stated, never 0
    };
    std::map<std::string, Entry> byUuid;
    std::set<uint32_t> schemaIds;
    for (const DeviceInfo& d : devices)
    {
        const auto [it, inserted] = byUuid.try_emplace(d.uuid);
        if (inserted)
        {
            it->second.schemaId = d.schemaId;
            schemaIds.insert(d.schemaId);
        }
        it->second.sensorIds.insert(it->second.sensorIds.end(),
                                    d.sensorIds.begin(), d.sensorIds.end());
        for (const auto& [id, periodMs] : d.sensorPeriods)
        {
            if (periodMs != 0)
            {
                it->second.periods.try_emplace(id, periodMs);
            }
        }
    }

    out["DeviceSchemas"] = nlohmann::json::array();
    for (uint32_t schemaId : schemaIds)
    {
        const std::string sid = std::to_string(schemaId);
        // A schema the static manifest does not know is listed with the id
        // only, so every SchemaId a device names has its row
        const nlohmann::json* row = &empty;
        if (const auto schema = schemas.find(sid); schema != schemas.end())
        {
            if (const auto ds = schema->find("DeviceSchema");
                ds != schema->end())
            {
                row = &*ds;
            }
        }
        nlohmann::json o;
        o["Id"] = sid;
        // Only Id is always there: a member the static manifest has no
        // value for is left out, not served as an empty string.
        for (const char* member :
             {"Name", "Version", "Type", "Manufacturer", "Model", "HWRevision"})
        {
            std::string text = textOf(*row, member);
            if (!text.empty())
            {
                o[member] = std::move(text);
            }
        }
        out["DeviceSchemas"].push_back(std::move(o));
    }

    out["Devices"] = nlohmann::json::array();
    for (auto& [uuid, entry] : byUuid)
    {
        const std::string sid = std::to_string(entry.schemaId);
        // The Sensors object of this device's schema, looked up once
        const nlohmann::json* sensors = &empty;
        if (const auto schema = schemas.find(sid); schema != schemas.end())
        {
            if (const auto rows = schema->find("Sensors");
                rows != schema->end() && rows->is_object())
            {
                sensors = &*rows;
            }
        }
        // An id two objects of one DeviceUUIDv8 both list is one row
        std::ranges::sort(entry.sensorIds);
        const auto repeated = std::ranges::unique(entry.sensorIds);
        entry.sensorIds.erase(repeated.begin(), repeated.end());
        nlohmann::json dev;
        dev["Id"] = uuid;
        dev["SchemaId"] = sid;
        dev["Sensors"] = nlohmann::json::array();
        for (int32_t id : entry.sensorIds)
        {
            nlohmann::json row;
            row["SensorId"] = id;
            row["Enabled"] = true;
            if (const auto r = sensors->find(std::to_string(id));
                r != sensors->end())
            {
                row["Name"] = textOf(*r, "Name");
                row["SensorTypeId"] = textOf(*r, "SensorTypeId");
                const auto stated = entry.periods.find(id);
                row["Periodms"] = stated != entry.periods.end()
                                      ? int64_t{stated->second}
                                      : periodOf(*r);
            }
            dev["Sensors"].push_back(std::move(row));
        }
        out["Devices"].push_back(std::move(dev));
    }
}

/** Compose the KnobManifest body (specification 1.5.1, section 15.5): one
 *  Knobs entry per announced knob, as {Type, DeviceUUIDv8, DeviceId,
 *  Index}. All entries are ordered together by DeviceUUIDv8, then Type,
 *  then Index, then DeviceId, so neither the order of the devices passed
 *  in, nor how the knobs of one DeviceUUIDv8 are spread over objects, nor
 *  the order of a Knobs property changes the body. The Type is the string
 *  the producer published, unchanged; Index is left out when the knob's
 *  locator carries no index. */
inline void composeKnobManifest(const std::vector<DeviceInfo>& devices,
                                nlohmann::json& out)
{
    struct Row
    {
        std::string_view uuid;
        std::string_view type;
        uint32_t index = knobIndexOmitted;
        std::string_view deviceId;
    };
    std::vector<Row> rows;
    for (const DeviceInfo& d : devices)
    {
        for (const auto& [type, index] : d.knobs)
        {
            rows.push_back(Row{d.uuid, type, index, d.deviceId});
        }
    }
    std::ranges::sort(rows, [](const Row& a, const Row& b) {
        return std::tie(a.uuid, a.type, a.index, a.deviceId) <
               std::tie(b.uuid, b.type, b.index, b.deviceId);
    });
    out["Knobs"] = nlohmann::json::array();
    for (const Row& row : rows)
    {
        nlohmann::json knob;
        knob["Type"] = row.type;
        knob["DeviceUUIDv8"] = row.uuid;
        knob["DeviceId"] = row.deviceId;
        if (row.index != knobIndexOmitted)
        {
            knob["Index"] = row.index;
        }
        out["Knobs"].push_back(std::move(knob));
    }
}

/**
 * One DeviceInfo per (service, path) pair the mapper returned for the
 * Device interface, in mapper order. Objects of every producer service are
 * merged into the one list; a path two services both serve yields two
 * entries, one per owner, so nothing a producer publishes is dropped.
 */
inline std::vector<DeviceInfo> deviceObjectsOf(
    const dbus::utility::MapperGetSubTreeResponse& subtree)
{
    std::vector<DeviceInfo> devices;
    for (const auto& [path, services] : subtree)
    {
        for (const auto& [service, interfaces] : services)
        {
            DeviceInfo d;
            d.service = service;
            d.path = path;
            devices.push_back(std::move(d));
        }
    }
    return devices;
}

/** Copy a property value of the expected type; false when the value has
 *  another type, and the target is then left as it was. */
template <typename T>
inline bool valueAs(const dbus::utility::DbusVariantType& value, T& out)
{
    const T* v = std::get_if<T>(&value);
    if (v == nullptr)
    {
        return false;
    }
    out = *v;
    return true;
}

/** Fill a DeviceInfo from the GetAll of its Device interface. Only
 *  SchemaId, DeviceUUIDv8, DeviceId, SensorIds, SensorPeriods and Knobs
 *  are read; any other property is ignored, and a missing one leaves the
 *  default (a producer that publishes no SensorPeriods states no period).
 *  False when one of the six is there with another type than the
 *  interface defines. */
inline bool unpackDevice(const dbus::utility::DBusPropertiesMap& properties,
                         DeviceInfo& d)
{
    bool ok = true;
    for (const auto& [name, value] : properties)
    {
        if (name == "SchemaId")
        {
            ok = valueAs(value, d.schemaId) && ok;
        }
        else if (name == "DeviceUUIDv8")
        {
            ok = valueAs(value, d.uuid) && ok;
        }
        else if (name == "DeviceId")
        {
            ok = valueAs(value, d.deviceId) && ok;
        }
        else if (name == "SensorIds")
        {
            ok = valueAs(value, d.sensorIds) && ok;
        }
        else if (name == "SensorPeriods")
        {
            ok = valueAs(value, d.sensorPeriods) && ok;
        }
        else if (name == "Knobs")
        {
            ok = valueAs(value, d.knobs) && ok;
        }
    }
    return ok;
}

/**
 * Order by DeviceUUIDv8, then by service and path, so the body (and with
 * it the ETag) does not depend on which service answered first or on
 * where a producer placed the object.
 */
inline void sortDevices(std::vector<DeviceInfo>& devices)
{
    std::ranges::sort(devices, [](const DeviceInfo& a, const DeviceInfo& b) {
        return std::tie(a.uuid, a.service, a.path) <
               std::tie(b.uuid, b.service, b.path);
    });
}

/** Leave out every object whose DeviceUUIDv8 is empty or was not
 *  published: it has no identity a client could use, and several of them
 *  would otherwise merge into one entry with an empty Id. Such an object
 *  appears in the views once its producer has published the identifier. */
inline void dropDevicesWithoutUuid(std::vector<DeviceInfo>& devices)
{
    std::erase_if(devices, [](const DeviceInfo& d) {
        if (!d.uuid.empty())
        {
            return false;
        }
        BMCWEB_LOG_DEBUG("NST device object {} {} has no DeviceUUIDv8 yet; "
                         "left out of the manifest views",
                         d.service, d.path);
        return true;
    });
}

/** The whole body of one view from the device list and the static
 *  manifest (the static manifest is used by the sensor view only). Objects
 *  without a DeviceUUIDv8 are left out of both views. */
inline void composeManifest(Kind kind, const std::string& managerId,
                            const nlohmann::json& staticManifest,
                            std::vector<DeviceInfo>& devices,
                            nlohmann::json& json)
{
    dropDevicesWithoutUuid(devices);
    sortDevices(devices);
    json["@odata.type"] = odataTypeOf(kind);
    json["@odata.id"] =
        boost::urls::format("/redfish/v1/Managers/{}/Oem/Nvidia/NST/{}",
                            managerId, segmentOf(kind));
    json["Id"] = segmentOf(kind);
    json["Name"] = nameOf(kind);
    if (kind == Kind::Sensor)
    {
        composeSensorManifest(staticManifest, devices, json);
    }
    else
    {
        composeKnobManifest(devices, json);
    }
}

/** One GET in flight: the device objects collected until the last reply. */
struct Collect
{
    std::shared_ptr<bmcweb::AsyncResp> asyncResp;
    std::string managerId;
    Kind kind = Kind::Sensor;
    std::vector<DeviceInfo> devices;
    size_t pending = 0;
    bool failed = false;

    void finish()
    {
        if (failed)
        {
            return;
        }
        nlohmann::json staticManifest = nlohmann::json::object();
        if (kind == Kind::Sensor)
        {
            staticManifest = loadStaticManifest();
            if (staticManifest.empty())
            {
                BMCWEB_LOG_WARNING(
                    "NST static sensor manifest {} missing; serving ids only",
                    staticManifestPath);
            }
        }
        composeManifest(kind, managerId, staticManifest, devices,
                        asyncResp->res.jsonValue);
    }
};

inline void afterDeviceProperties(
    const std::shared_ptr<Collect>& c, size_t index,
    const boost::system::error_code& ec,
    const dbus::utility::DBusPropertiesMap& properties)
{
    if (c->failed)
    {
        return;
    }
    if (ec)
    {
        BMCWEB_LOG_ERROR("NST device object {} {} read failed: {}",
                         c->devices[index].service, c->devices[index].path, ec);
        c->failed = true;
        messages::internalError(c->asyncResp->res);
        return;
    }
    if (!unpackDevice(properties, c->devices[index]))
    {
        BMCWEB_LOG_ERROR("NST device object {} {}: a property has another type",
                         c->devices[index].service, c->devices[index].path);
        c->failed = true;
        messages::internalError(c->asyncResp->res);
        return;
    }
    if (--c->pending == 0)
    {
        c->finish();
    }
}

inline void afterDeviceSubTree(
    const std::shared_ptr<Collect>& c, const boost::system::error_code& ec,
    const dbus::utility::MapperGetSubTreeResponse& subtree)
{
    // The mapper's own "not found" is an empty view; any other failure of
    // the lookup, an sd-bus EIO included, is an error.
    if (ec && !isObjectMapperNotFound(ec))
    {
        BMCWEB_LOG_ERROR("NST device lookup failed: {}", ec);
        messages::internalError(c->asyncResp->res);
        return;
    }
    c->devices = deviceObjectsOf(subtree);
    if (c->devices.empty())
    {
        // No producer publishes a device on this Manager: an empty view,
        // not an error.
        c->finish();
        return;
    }
    c->pending = c->devices.size();
    for (size_t i = 0; i < c->devices.size(); ++i)
    {
        // The Device interface alone: whatever else the object carries is
        // not read.
        dbus::utility::getAllProperties(
            c->devices[i].service, c->devices[i].path, deviceIface,
            std::bind_front(afterDeviceProperties, c, i));
    }
}

/** Compose one view for a Manager that has NST; the route handler
 *  (nvidia_nst::handleManifestGet) checks the Manager id and that NST is
 *  present first. */
inline void getManifest(Kind kind,
                        const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
                        const std::string& managerId)
{
    auto c = std::make_shared<Collect>();
    c->asyncResp = asyncResp;
    c->managerId = managerId;
    c->kind = kind;
    // By interface from the root, any depth: nothing here assumes a
    // service name or a path.
    dbus::utility::getSubTreeReportNotFound(
        "/", 0, deviceInterfaces, std::bind_front(afterDeviceSubTree, c));
}

} // namespace nvidia_nst_manifest
} // namespace redfish
