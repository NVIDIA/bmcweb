/*
 * SPDX-FileCopyrightText: Copyright (c) 2021-2024 NVIDIA CORPORATION &
 * AFFILIATES. All rights reserved. SPDX-License-Identifier: Apache-2.0
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 * http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */
/*!
 * @file    conditions_utils.cpp
 * @brief   Source code for utility functions of handling service conditions.
 */

#pragma once
#include "async_resp.hpp"
#include "dbus_object_walk.hpp"
#include "dbus_singleton.hpp"
#include "io_context_singleton.hpp"
#include "logging.hpp"
#include "utils/dbus_log_utils.hpp"
#include "utils/dbus_utils.hpp"
#include "utils/nvidia_device_prefix.hpp"
#include "utils/nvidia_time_utils.hpp"
#include "utils/origin_utils.hpp"
#include "utils/time_utils.hpp"

#include <systemd/sd-bus.h>

#include <boost/asio/post.hpp>
#include <sdbusplus/bus/match.hpp>
#include <sdbusplus/message.hpp>
#include <sdbusplus/unpack_properties.hpp>

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <deque>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace redfish
{
namespace conditions_utils
{

// Unresolved condition entries, kept current by phosphor-logging signals.
// Switched off (requests read GetAll) above maxCacheBytes or on a bad entry.
namespace conditions_cache
{

struct ConditionRecord
{
    std::string originOfCondition;
    std::string id;
    std::string deviceName;
    std::string severity; // "Critical" / "Warning"
    std::string messageArgs;
    std::string timestamp;
    std::string messageId;
};

struct Entry
{
    std::vector<std::shared_ptr<const ConditionRecord>> records;
};

using Waiter = std::function<void(const boost::system::error_code&,
                                  const std::shared_ptr<const Entry>&)>;

constexpr std::string_view logService = "xyz.openbmc_project.Logging";
constexpr std::string_view logPath = "/xyz/openbmc_project/logging";
constexpr std::string_view namespaceIface =
    "xyz.openbmc_project.Logging.Namespace";
constexpr std::string_view entryIface = "xyz.openbmc_project.Logging.Entry";
constexpr std::string_view entryPrefix = "/xyz/openbmc_project/logging/entry/";
constexpr std::string_view defaultBin = "default";
constexpr std::string_view allNamespaces = "Namespace.All";
constexpr std::string_view unresolvedFilter =
    "xyz.openbmc_project.Logging.Namespace.ResolvedFilterType.Unresolved";
constexpr size_t maxCacheBytes = size_t{1024} * 1024;

struct Rec
{
    uint32_t id = 0;
    std::shared_ptr<const ConditionRecord> cond;
    std::string nsValue; // AdditionalData "namespace" ("" if absent)
    std::string bin;     // resolved bin name
    std::string pathKey; // object path string (sort key)
    bool resolved = false;
};

struct EntryFields
{
    bool malformed = false; // a property has the wrong type
    std::optional<uint32_t> id;
    std::optional<std::string> severity;
    bool hasMessage = false;
    std::optional<std::vector<std::pair<std::string, std::string>>>
        additionalData;
    std::optional<uint64_t> timestampMs;
    std::optional<bool> resolved;
};

using GetAllHandler = std::function<void(const boost::system::error_code&,
                                         sdbusplus::message_t&)>;
using GetStatsHandler = std::function<void(const boost::system::error_code&,
                                           std::string_view errorName)>;
using GetEntryHandler = std::function<void(
    const boost::system::error_code&, const dbus::utility::DBusPropertiesMap&)>;

// Replaced by unit tests
struct Backend
{
    std::function<void(const std::string& logNamespace, GetAllHandler&&)>
        getAll;
    std::function<void(const std::string& name, GetStatsHandler&&)> getStats;
    std::function<void(const std::string& path, GetEntryHandler&&)> getEntry;
};

inline void dbusGetAll(const std::string& logNamespace, GetAllHandler&& handler)
{
    dbus::utility::getAllNameSpaceObjectsMessage(
        std::string(logService), sdbusplus::object_path(std::string(logPath)),
        std::string(namespaceIface), logNamespace,
        std::string(unresolvedFilter), std::move(handler));
}

inline void dbusGetStats(const std::string& name, GetStatsHandler&& handler)
{
    dbus::utility::async_method_call(
        [handler = std::move(handler)](
            const boost::system::error_code& ec,
            const sdbusplus::message_t& msg,
            const std::tuple<uint32_t, uint64_t>& /*stats*/) {
            const sd_bus_error* err = msg.get_error();
            handler(ec,
                    (err != nullptr && err->name != nullptr) ? err->name : "");
        },
        std::string(logService), std::string(logPath),
        std::string(namespaceIface), "GetStats", name);
}

inline void dbusGetEntry(const std::string& path, GetEntryHandler&& handler)
{
    dbus::utility::getAllProperties(std::string(logService), path,
                                    std::string(entryIface),
                                    std::move(handler));
}

using Task = std::function<void(std::function<void()> done)>;

struct State
{
    Backend backend{dbusGetAll, dbusGetStats, dbusGetEntry};
    bool loaded = false;
    std::map<uint32_t, Rec> recs;
    // bin -> (pathKey -> id); unresolved and resolved alike
    std::map<std::string, std::map<std::string, uint32_t>, std::less<>> byBin;
    std::map<std::string, uint32_t> all; // pathKey -> id
    std::map<std::string, bool, std::less<>> isBin;
    std::deque<Task> queue;
    bool running = false;
    std::vector<std::unique_ptr<sdbusplus::bus::match_t>> matches;
    uint64_t epoch = 0;    // bumps when the logging service restarts
    size_t bytes = 0;      // approximate RAM of the records
    bool disabled = false; // too big or malformed: per-request reads
    bool loadQueued = false;
};

inline State& state()
{
    static State s;
    return s;
}

inline void runNext();
inline void requestReload();

inline void enqueue(Task&& t)
{
    State& s = state();
    s.queue.emplace_back(std::move(t));
    if (!s.running)
    {
        runNext();
    }
}

inline void runNext()
{
    State& s = state();
    if (s.queue.empty())
    {
        s.running = false;
        return;
    }
    s.running = true;
    Task t = std::move(s.queue.front());
    s.queue.pop_front();
    // continue asynchronously so long queues don't deepen the stack
    t([]() { boost::asio::post(getIoContext(), runNext); });
}

inline std::string pathKeyOf(uint32_t id)
{
    std::string p(entryPrefix);
    p += std::to_string(id);
    return p;
}

// Returns false if a property has the wrong type; absent ones stay unset
inline bool readFields(const dbus::utility::DBusPropertiesMap& props,
                       EntryFields& f)
{
    const uint32_t* id = nullptr;
    const std::string* severity = nullptr;
    const std::string* message = nullptr;
    const std::vector<std::pair<std::string, std::string>>* additionalData =
        nullptr;
    const uint64_t* timestampMs = nullptr;
    const bool* resolved = nullptr;
    if (!sdbusplus::unpackPropertiesNoThrow(
            dbus_utils::UnpackErrorPrinter(), props, "Id", id, "Severity",
            severity, "Message", message, "AdditionalData", additionalData,
            "Timestamp", timestampMs, "Resolved", resolved))
    {
        f.malformed = true;
        return false;
    }
    if (id != nullptr)
    {
        f.id = *id;
    }
    if (severity != nullptr)
    {
        f.severity = *severity;
    }
    f.hasMessage = message != nullptr;
    if (additionalData != nullptr)
    {
        f.additionalData = *additionalData;
    }
    if (timestampMs != nullptr)
    {
        f.timestampMs = *timestampMs;
    }
    if (resolved != nullptr)
    {
        f.resolved = *resolved;
    }
    return true;
}

inline std::shared_ptr<const ConditionRecord> makeCondition(
    uint32_t id, std::string_view level,
    const std::vector<std::pair<std::string, std::string>>& additionalData,
    std::optional<uint64_t> timestampMs)
{
    redfish::AdditionalData additional(additionalData);
    auto cond = std::make_shared<ConditionRecord>();
    if (additional.contains("REDFISH_ORIGIN_OF_CONDITION"))
    {
        cond->originOfCondition = additional["REDFISH_ORIGIN_OF_CONDITION"];
    }
    if (additional.contains("REDFISH_MESSAGE_ARGS"))
    {
        cond->messageArgs = additional["REDFISH_MESSAGE_ARGS"];
    }
    if (additional.contains("REDFISH_MESSAGE_ID"))
    {
        cond->messageId = additional["REDFISH_MESSAGE_ID"];
    }
    if (additional.contains("DEVICE_NAME"))
    {
        cond->deviceName = additional["DEVICE_NAME"];
    }
    cond->id = std::to_string(id);
    cond->severity = level;
    std::time_t timestamp{};
    if (timestampMs)
    {
        timestamp = redfish::time_utils::getTimestamp(*timestampMs);
    }
    cond->timestamp =
        redfish::time_utils::getDateTimeUint(static_cast<uint64_t>(timestamp));
    return cond;
}

// false: malformed entry; rec empty: not a condition
inline bool makeRec(const EntryFields& f, std::optional<Rec>& rec)
{
    constexpr std::string_view prefix =
        "xyz.openbmc_project.Logging.Entry.Level.";
    if (f.malformed || !f.id || !f.severity || !f.hasMessage)
    {
        return false;
    }
    std::string_view level(*f.severity);
    if (!level.starts_with(prefix) || !f.additionalData)
    {
        return true;
    }
    level.remove_prefix(prefix.size());
    if (level != "Critical" && level != "Warning")
    {
        return true;
    }
    Rec& r = rec.emplace();
    r.id = *f.id;
    r.cond = makeCondition(*f.id, level, *f.additionalData, f.timestampMs);
    for (const auto& [k, v] : *f.additionalData)
    {
        if (k == "namespace")
        {
            r.nsValue = v; // the last one wins, as in createEntry()
        }
    }
    r.pathKey = pathKeyOf(*f.id);
    r.resolved = f.resolved.value_or(false);
    return true;
}

inline size_t recBytes(const Rec& r)
{
    const ConditionRecord& c = *r.cond;
    return 256 + c.originOfCondition.size() + c.id.size() +
           c.deviceName.size() + c.severity.size() + c.messageArgs.size() +
           c.timestamp.size() + c.messageId.size() + r.nsValue.size() +
           r.bin.size() + 3 * r.pathKey.size();
}

inline void clearRecords()
{
    State& s = state();
    s.recs.clear();
    s.byBin.clear();
    s.all.clear();
    s.bytes = 0;
}

inline void disableCache(std::string_view reason)
{
    BMCWEB_LOG_WARNING("Conditions cache off ({}); using per-request reads",
                       reason);
    State& s = state();
    s.disabled = true;
    s.loaded = false;
    clearRecords();
}

inline void unindex(uint32_t id)
{
    State& s = state();
    auto it = s.recs.find(id);
    if (it == s.recs.end())
    {
        return;
    }
    auto b = s.byBin.find(it->second.bin);
    if (b != s.byBin.end())
    {
        b->second.erase(it->second.pathKey);
    }
    s.all.erase(it->second.pathKey);
    s.bytes -= std::min(s.bytes, recBytes(it->second));
    s.recs.erase(it);
}

inline void indexRec(Rec&& r)
{
    State& s = state();
    if (s.disabled)
    {
        return;
    }
    unindex(r.id);
    auto known = s.isBin.find(r.nsValue);
    bool bin = !r.nsValue.empty() && known != s.isBin.end() && known->second;
    r.bin = bin ? r.nsValue : std::string(defaultBin);
    s.byBin[r.bin][r.pathKey] = r.id;
    s.all[r.pathKey] = r.id;
    s.bytes += recBytes(r);
    s.recs.insert_or_assign(r.id, std::move(r));
    if (s.bytes > maxCacheBytes)
    {
        disableCache("over the size limit");
    }
}

inline void afterGetStatsForBin(
    const std::string& name, const std::shared_ptr<size_t>& remaining,
    const std::shared_ptr<std::function<void()>>& done, uint64_t epoch,
    const boost::system::error_code& ec, std::string_view errorName)
{
    State& s = state();
    if (epoch == s.epoch)
    {
        if (!ec)
        {
            s.isBin[name] = true;
        }
        // Only "not found" means "not a bin"
        else if (errorName ==
                 "xyz.openbmc_project.Common.Error.ResourceNotFound")
        {
            s.isBin[name] = false;
        }
        else
        {
            BMCWEB_LOG_ERROR("GetStats({}) failed: {}", name, ec);
            s.isBin.erase(name);
            s.loaded = false;
        }
    }
    if (--(*remaining) == 0)
    {
        (*done)();
    }
}

inline void resolveBins(std::vector<std::string> names,
                        std::function<void()> done)
{
    State& s = state();
    std::erase_if(names, [&s](const std::string& n) {
        return n.empty() || s.isBin.contains(n);
    });
    std::ranges::sort(names);
    auto [first, last] = std::ranges::unique(names);
    names.erase(first, last);
    if (names.empty())
    {
        done();
        return;
    }
    auto remaining = std::make_shared<size_t>(names.size());
    auto doneShared = std::make_shared<std::function<void()>>(std::move(done));
    for (const std::string& n : names)
    {
        s.backend.getStats(n, std::bind_front(afterGetStatsForBin, n, remaining,
                                              doneShared, s.epoch));
    }
}

inline void indexOne(uint64_t epoch, Rec& r, const std::function<void()>& done)
{
    if (epoch == state().epoch)
    {
        indexRec(std::move(r));
    }
    done();
}

inline void applyEntry(const EntryFields& f, const std::function<void()>& done)
{
    std::optional<Rec> r;
    if (!f.id || !makeRec(f, r))
    {
        disableCache("malformed entry");
    }
    else if (!r || r->resolved)
    {
        unindex(*f.id);
    }
    else
    {
        std::string ns = r->nsValue;
        resolveBins({std::move(ns)}, std::bind_front(indexOne, state().epoch,
                                                     std::move(*r), done));
        return;
    }
    done();
}

enum class Collected
{
    ok,
    tooBig,
    malformed,
};

inline Collected collectRecs(sdbusplus::message_t& msg, std::vector<Rec>& out,
                             size_t limit)
{
    Collected result = Collected::ok;
    size_t bytes = 0;
    auto addEntry = [&](const sdbusplus::object_path& /*path*/,
                        const dbus::utility::DBusInterfacesMap& ifaces) {
        for (const auto& [iface, props] : ifaces)
        {
            if (iface != entryIface)
            {
                continue;
            }
            EntryFields f;
            std::optional<Rec> r;
            if (!readFields(props, f) || !makeRec(f, r))
            {
                result = Collected::malformed;
                return false;
            }
            if (!r)
            {
                continue;
            }
            bytes += recBytes(*r);
            if (bytes > limit)
            {
                result = Collected::tooBig;
                return false;
            }
            out.emplace_back(std::move(*r));
        }
        return true;
    };
    if (!dbus::utility::forEachManagedObject(msg, addEntry))
    {
        return Collected::malformed;
    }
    return result;
}

inline void indexLoaded(uint64_t epoch,
                        const std::shared_ptr<std::vector<Rec>>& recs,
                        const std::function<void()>& done)
{
    if (epoch == state().epoch)
    {
        for (Rec& r : *recs)
        {
            indexRec(std::move(r));
        }
    }
    done();
}

inline void afterLoad(uint64_t epoch, const std::function<void()>& done,
                      const boost::system::error_code& ec,
                      sdbusplus::message_t& msg)
{
    State& s = state();
    if (epoch != s.epoch)
    {
        done();
        return;
    }
    if (ec)
    {
        BMCWEB_LOG_ERROR("Logging GetAll(Namespace.All) failed: {}", ec);
        s.loaded = false;
        done();
        return;
    }
    auto recs = std::make_shared<std::vector<Rec>>();
    Collected result = collectRecs(msg, *recs, maxCacheBytes);
    if (result != Collected::ok)
    {
        disableCache(result == Collected::tooBig ? "over the size limit"
                                                 : "malformed entry");
        done();
        return;
    }
    clearRecords();
    s.disabled = false;
    s.loaded = true;
    std::vector<std::string> names;
    names.reserve(recs->size());
    for (const Rec& r : *recs)
    {
        names.emplace_back(r.nsValue);
    }
    resolveBins(std::move(names),
                std::bind_front(indexLoaded, epoch, recs, done));
}

// One load at a time per epoch
inline void loadDone(uint64_t epoch, const std::function<void()>& done)
{
    if (epoch == state().epoch)
    {
        state().loadQueued = false;
    }
    done();
}

inline void loadTask(const std::function<void()>& done)
{
    State& s = state();
    std::function<void()> finish = std::bind_front(loadDone, s.epoch, done);
    s.backend.getAll(std::string(allNamespaces),
                     std::bind_front(afterLoad, s.epoch, std::move(finish)));
}

inline void addTask(const EntryFields& f, const std::function<void()>& done)
{
    if (!state().loaded)
    {
        done();
        return;
    }
    applyEntry(f, done);
}

inline void onAdded(sdbusplus::message_t& msg)
{
    sdbusplus::object_path path;
    dbus::utility::DBusInterfacesMap ifaces;
    try
    {
        msg.read(path, ifaces);
    }
    catch (const std::exception&)
    {
        return;
    }
    if (!path.str.starts_with(entryPrefix))
    {
        return;
    }
    for (const auto& [iface, props] : ifaces)
    {
        if (iface == entryIface)
        {
            EntryFields f;
            readFields(props, f);
            enqueue(std::bind_front(addTask, std::move(f)));
        }
    }
}

inline std::optional<uint32_t> idFromPath(std::string_view p)
{
    if (!p.starts_with(entryPrefix))
    {
        return std::nullopt;
    }
    p.remove_prefix(entryPrefix.size());
    uint32_t id = 0;
    auto [ptr, ec] = std::from_chars(p.begin(), p.end(), id);
    if (ec != std::errc() || ptr != p.end())
    {
        return std::nullopt;
    }
    return id;
}

inline void removeTask(uint32_t id, const std::function<void()>& done)
{
    unindex(id);
    done();
}

inline void onRemoved(sdbusplus::message_t& msg)
{
    sdbusplus::object_path path;
    std::vector<std::string> ifaces;
    try
    {
        msg.read(path, ifaces);
    }
    catch (const std::exception&)
    {
        return;
    }
    std::optional<uint32_t> id = idFromPath(path.str);
    if (id && std::ranges::find(ifaces, entryIface) != ifaces.end())
    {
        enqueue(std::bind_front(removeTask, *id));
    }
}

inline void afterRefetch(uint64_t epoch, uint32_t id,
                         const std::function<void()>& done,
                         const boost::system::error_code& ec,
                         const dbus::utility::DBusPropertiesMap& props)
{
    if (epoch != state().epoch)
    {
        done();
        return;
    }
    if (ec)
    {
        // Answer from D-Bus until the reload has run
        BMCWEB_LOG_DEBUG("Refetch of log entry {} failed: {}", id, ec);
        unindex(id);
        state().loaded = false;
        requestReload();
        done();
        return;
    }
    EntryFields f;
    readFields(props, f);
    applyEntry(f, done);
}

// Resolved=true drops the record; anything else reads the entry again
inline void changeTask(uint32_t id, const EntryFields& f, bool onlyResolved,
                       const std::function<void()>& done)
{
    State& s = state();
    if (!s.loaded)
    {
        done();
        return;
    }
    if (onlyResolved)
    {
        if (f.resolved && *f.resolved)
        {
            unindex(id);
        }
        else if (f.resolved && !s.recs.contains(id))
        {
            s.backend.getEntry(
                pathKeyOf(id),
                std::bind_front(afterRefetch, s.epoch, id, done));
            return;
        }
        done();
        return;
    }
    s.backend.getEntry(pathKeyOf(id),
                       std::bind_front(afterRefetch, s.epoch, id, done));
}

inline void onChanged(sdbusplus::message_t& msg)
{
    std::string iface;
    dbus::utility::DBusPropertiesMap changed;
    std::vector<std::string> invalidated;
    try
    {
        msg.read(iface, changed, invalidated);
    }
    catch (const std::exception&)
    {
        return;
    }
    const char* p = msg.get_path();
    std::optional<uint32_t> id =
        p != nullptr ? idFromPath(p) : std::optional<uint32_t>();
    if (iface != entryIface || !id)
    {
        return;
    }
    EntryFields f;
    bool onlyResolved = readFields(changed, f) && !f.id && !f.severity &&
                        !f.hasMessage && !f.additionalData && !f.timestampMs &&
                        invalidated.empty();
    enqueue(std::bind_front(changeTask, *id, std::move(f), onlyResolved));
}

inline void onOwnerChanged(sdbusplus::message_t& msg)
{
    std::string name;
    std::string oldOwner;
    std::string newOwner;
    try
    {
        msg.read(name, oldOwner, newOwner);
    }
    catch (const std::exception&)
    {
        return;
    }
    State& s = state();
    s.epoch++;
    s.loaded = false;
    s.disabled = false;
    s.loadQueued = false;
    s.isBin.clear();
    clearRecords();
    if (!newOwner.empty())
    {
        requestReload();
    }
}

inline void ensureMatches()
{
    State& s = state();
    if (!s.matches.empty())
    {
        return;
    }
    s.matches.emplace_back(std::make_unique<sdbusplus::bus::match_t>(
        *crow::connections::systemBus,
        "type='signal',sender='xyz.openbmc_project.Logging',"
        "interface='org.freedesktop.DBus.ObjectManager',"
        "member='InterfacesAdded',path='/xyz/openbmc_project/logging'",
        onAdded));
    s.matches.emplace_back(std::make_unique<sdbusplus::bus::match_t>(
        *crow::connections::systemBus,
        "type='signal',sender='xyz.openbmc_project.Logging',"
        "interface='org.freedesktop.DBus.ObjectManager',"
        "member='InterfacesRemoved',path='/xyz/openbmc_project/logging'",
        onRemoved));
    s.matches.emplace_back(std::make_unique<sdbusplus::bus::match_t>(
        *crow::connections::systemBus,
        "type='signal',sender='xyz.openbmc_project.Logging',"
        "interface='org.freedesktop.DBus.Properties',"
        "member='PropertiesChanged',"
        "path_namespace='/xyz/openbmc_project/logging/entry'",
        onChanged));
    s.matches.emplace_back(std::make_unique<sdbusplus::bus::match_t>(
        *crow::connections::systemBus,
        sdbusplus::bus::match::rules::nameOwnerChanged(
            "xyz.openbmc_project.Logging"),
        onOwnerChanged));
}

inline void requestReload()
{
    State& s = state();
    if (s.loadQueued)
    {
        return;
    }
    s.loadQueued = true;
    enqueue(loadTask);
}

inline void afterDirectQuery(const Waiter& waiter,
                             const boost::system::error_code& ec,
                             sdbusplus::message_t& msg)
{
    if (ec)
    {
        waiter(ec, nullptr);
        return;
    }
    std::vector<Rec> recs;
    if (collectRecs(msg, recs, std::numeric_limits<size_t>::max()) !=
        Collected::ok)
    {
        waiter(boost::system::errc::make_error_code(
                   boost::system::errc::bad_message),
               nullptr);
        return;
    }
    auto entry = std::make_shared<Entry>();
    entry->records.reserve(recs.size());
    for (Rec& r : recs)
    {
        entry->records.emplace_back(std::move(r.cond));
    }
    waiter(ec, entry);
}

inline void directQuery(const std::string& logNamespace, Waiter&& waiter)
{
    state().backend.getAll(
        logNamespace, std::bind_front(afterDirectQuery, std::move(waiter)));
}

inline void start()
{
    boost::asio::post(getIoContext(), []() {
        ensureMatches();
        requestReload();
    });
}

inline void readDirectly(const std::string& logNamespace, Waiter&& waiter)
{
    if (!state().disabled)
    {
        requestReload();
    }
    directQuery(logNamespace, std::move(waiter));
}

inline std::shared_ptr<const Entry> cachedConditions(
    std::string_view logNamespace)
{
    State& s = state();
    const std::map<std::string, uint32_t>* index = &s.all;
    if (logNamespace != allNamespaces)
    {
        auto known = s.isBin.find(logNamespace);
        bool bin = known != s.isBin.end() && known->second;
        auto b = s.byBin.find(bin ? logNamespace : defaultBin);
        index = b != s.byBin.end() ? &b->second : nullptr;
    }
    auto entry = std::make_shared<Entry>();
    if (index != nullptr)
    {
        entry->records.reserve(index->size());
        for (const auto& [pathKey, id] : *index)
        {
            const Rec& r = s.recs.at(id);
            if (!r.resolved)
            {
                entry->records.emplace_back(r.cond);
            }
        }
    }
    return entry;
}

inline void answerQuery(const std::string& logNamespace, Waiter& waiter,
                        const std::function<void()>& done)
{
    if (state().disabled || !state().loaded)
    {
        readDirectly(logNamespace, std::move(waiter));
    }
    else
    {
        boost::asio::post(
            getIoContext(),
            std::bind_front(std::move(waiter), boost::system::error_code{},
                            cachedConditions(logNamespace)));
    }
    done();
}

inline void queryTask(const std::string& logNamespace, Waiter& waiter,
                      const std::function<void()>& done)
{
    if (logNamespace == allNamespaces || !state().loaded)
    {
        answerQuery(logNamespace, waiter, done);
        return;
    }
    resolveBins({logNamespace}, std::bind_front(answerQuery, logNamespace,
                                                std::move(waiter), done));
}

inline void getConditions(const std::string& logNamespace, Waiter&& waiter)
{
    ensureMatches();
    if (state().disabled || !state().loaded)
    {
        readDirectly(logNamespace, std::move(waiter));
        return;
    }
    enqueue(std::bind_front(queryTask, logNamespace, std::move(waiter)));
}

inline void addConditions(const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
                          const Entry& entry, const std::string* chassisFilter)
{
    for (const std::shared_ptr<const ConditionRecord>& recPtr : entry.records)
    {
        const ConditionRecord& rec = *recPtr;
        if (chassisFilter != nullptr &&
            rec.messageArgs.find(*chassisFilter) == std::string::npos)
        {
            continue;
        }
        origin_utils::convertDbusObjectToOriginOfCondition(
            rec.originOfCondition, rec.id, asyncResp, asyncResp->res.jsonValue,
            rec.deviceName, rec.severity, rec.messageArgs, rec.timestamp,
            rec.messageId);
    }
}

} // namespace conditions_cache

inline void handleDeviceServiceConditions(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisId)
{
    conditions_cache::getConditions(
        chassisId,
        [asyncResp, chassisId](
            const boost::system::error_code& ec,
            const std::shared_ptr<const conditions_cache::Entry>& entry) {
            if (ec)
            {
                // ignore the error while BMC is booting
                if (ec.value() !=
                    boost::system::errc::no_such_device_or_address)
                {
                    BMCWEB_LOG_ERROR(
                        "getLogEntriesIfaceData resp_handler got error {}", ec);
                    messages::internalError(asyncResp->res);
                }
                return;
            }
            conditions_cache::addConditions(asyncResp, *entry, &chassisId);
        });
}

inline void handleServiceConditionsURI(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp)
{
    conditions_cache::getConditions(
        "Namespace.All",
        [asyncResp](
            const boost::system::error_code& ec,
            const std::shared_ptr<const conditions_cache::Entry>& entry) {
            if (ec)
            {
                messages::internalError(asyncResp->res);
                BMCWEB_LOG_ERROR(
                    "getLogEntriesIfaceData resp_handler got error {}", ec);
                return;
            }
            conditions_cache::addConditions(asyncResp, *entry, nullptr);
        });
}

/**
 * Utility function for populating Conditions
 * array of the ServiceConditions uri
 * at /redfish/v1/ServiceConditions or the Conditions
 * array of each device depending on the chassisId
 */

inline void populateServiceConditions(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& chassisId)
{
    BMCWEB_LOG_DEBUG("Populating service conditions for device {}", chassisId);
    if (!asyncResp->res.jsonValue.contains("@odata.id"))
    {
        BMCWEB_LOG_DEBUG("Service conditions not found for device {}",
                         chassisId);
        return;
    }
    std::string redfishUri =
        asyncResp->res.jsonValue.at("@odata.id").get<std::string>();
    if (redfishUri.empty())
    {
        BMCWEB_LOG_DEBUG("Service conditions not found for device {}",
                         chassisId);
        return;
    }
    BMCWEB_LOG_DEBUG("ON REDFISH URI {}", redfishUri);
    std::string chasId(device_prefix::strip(chassisId));
    bool isDevice = !chasId.empty();

    if (isDevice)
    {
        if (!asyncResp->res.jsonValue["Status"].contains("Conditions"))
        {
            asyncResp->res.jsonValue["Status"]["Conditions"] =
                nlohmann::json::array();
        }
        handleDeviceServiceConditions(asyncResp, chasId);
    }
    else
    {
        if (!asyncResp->res.jsonValue.contains("Conditions"))
        {
            asyncResp->res.jsonValue["Conditions"] = nlohmann::json::array();
        }
        handleServiceConditionsURI(asyncResp);
    }
}

} // namespace conditions_utils
} // namespace redfish
