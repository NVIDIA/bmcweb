// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES.
// All rights reserved.
#include "async_resp.hpp"
#include "dbus_singleton.hpp"
#include "dbus_utility.hpp"
#include "io_context_singleton.hpp"
#include "utils/conditions_utils.hpp"

#include <systemd/sd-bus.h>

#include <boost/asio/io_context.hpp>
#include <boost/beast/http/status.hpp>
#include <boost/system/errc.hpp>
#include <boost/system/error_code.hpp>
#include <sdbusplus/asio/connection.hpp>
#include <sdbusplus/message.hpp>
#include <sdbusplus/message/native_types.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

namespace redfish::conditions_utils::conditions_cache
{
namespace
{

using dbus::utility::DBusPropertiesMap;
using dbus::utility::DbusVariantType;

struct LogEntry
{
    uint32_t id = 0;
    std::string level = "Critical";
    std::string ns;
    std::string args = "GPU_0";
};

struct Result
{
    bool called = false;
    boost::system::error_code ec;
    std::vector<std::string> ids;
};

LogEntry entry(uint32_t id, std::string level = "Critical", std::string ns = "",
               std::string args = "GPU_0")
{
    return {id, std::move(level), std::move(ns), std::move(args)};
}

DBusPropertiesMap entryProps(const LogEntry& e)
{
    std::vector<std::pair<std::string, std::string>> additional{
        {"REDFISH_MESSAGE_ID", "ResourceEvent.1.0.ResourceErrorsDetected"},
        {"REDFISH_MESSAGE_ARGS", e.args},
        {"REDFISH_ORIGIN_OF_CONDITION", "/xyz/openbmc_project/inventory/x"},
        {"DEVICE_NAME", "GPU_0"}};
    if (!e.ns.empty())
    {
        additional.emplace_back("namespace", e.ns);
    }
    return {
        {"Id", DbusVariantType(e.id)},
        {"Severity",
         DbusVariantType("xyz.openbmc_project.Logging.Entry.Level." + e.level)},
        {"Message", DbusVariantType(std::string("msg"))},
        {"AdditionalData", DbusVariantType(std::move(additional))},
        {"Timestamp", DbusVariantType(uint64_t{1700000000000})},
        {"Resolved", DbusVariantType(false)},
    };
}

void setProperty(DBusPropertiesMap& props, const std::string& name,
                 std::optional<DbusVariantType> value)
{
    std::erase_if(props, [&name](const auto& p) { return p.first == name; });
    if (value)
    {
        props.emplace_back(name, std::move(*value));
    }
}

class ConditionsCacheTest : public ::testing::Test
{
  protected:
    boost::asio::io_context ioc;
    std::unique_ptr<sdbusplus::asio::connection> conn;
    std::vector<std::pair<std::string, GetAllHandler>> getAlls;
    std::vector<std::pair<std::string, GetStatsHandler>> getStats;
    std::vector<std::pair<std::string, GetEntryHandler>> getEntries;

    void SetUp() override
    {
        try
        {
            conn = std::make_unique<sdbusplus::asio::connection>(ioc);
        }
        catch (const std::exception& e)
        {
            GTEST_SKIP() << "D-Bus not available: " << e.what();
        }
        crow::connections::systemBus = conn.get();
        state() = State{};
        state().backend = {
            .getAll =
                [this](const std::string& ns, GetAllHandler&& h) {
                    getAlls.emplace_back(ns, std::move(h));
                },
            .getStats =
                [this](const std::string& name, GetStatsHandler&& h) {
                    getStats.emplace_back(name, std::move(h));
                },
            .getEntry =
                [this](const std::string& path, GetEntryHandler&& h) {
                    getEntries.emplace_back(path, std::move(h));
                },
        };
    }

    void TearDown() override
    {
        state() = State{};
        drain();
        crow::connections::systemBus = nullptr;
    }

    static void drain()
    {
        getIoContext().restart();
        getIoContext().poll();
    }

    sdbusplus::message_t message(const std::string& path,
                                 const std::string& iface,
                                 const std::string& member)
    {
        return conn->new_method_call("xyz.openbmc_project.Logging",
                                     path.c_str(), iface.c_str(),
                                     member.c_str());
    }

    static void seal(sdbusplus::message_t& msg)
    {
        sd_bus_message_seal(msg.get(), 0, 0);
        sd_bus_message_rewind(msg.get(), 1);
    }

    sdbusplus::message_t getAllReply(
        const std::vector<DBusPropertiesMap>& entries)
    {
        auto msg = message("/xyz/openbmc_project/logging",
                           "xyz.openbmc_project.Logging.Namespace", "GetAll");
        dbus::utility::ManagedObjectType objects;
        for (const DBusPropertiesMap& props : entries)
        {
            uint32_t id = 0;
            for (const auto& [name, value] : props)
            {
                if (const uint32_t* v = std::get_if<uint32_t>(&value);
                    name == "Id" && v != nullptr)
                {
                    id = *v;
                }
            }
            objects.emplace_back(sdbusplus::object_path(pathKeyOf(id)),
                                 dbus::utility::DBusInterfacesMap{
                                     {std::string(entryIface), props}});
        }
        // phosphor-logging replies from a map keyed by object path
        std::ranges::sort(objects, {},
                          [](const auto& o) { return o.first.str; });
        msg.append(objects);
        seal(msg);
        return msg;
    }

    sdbusplus::message_t getAllReply(const std::vector<LogEntry>& entries)
    {
        std::vector<DBusPropertiesMap> props;
        props.reserve(entries.size());
        for (const LogEntry& e : entries)
        {
            props.emplace_back(entryProps(e));
        }
        return getAllReply(props);
    }

    // Answers the oldest pending GetAll and runs the queue
    template <typename Entries>
    std::string answerGetAll(const Entries& entries)
    {
        EXPECT_FALSE(getAlls.empty());
        if (getAlls.empty())
        {
            return {};
        }
        auto [ns, handler] = std::move(getAlls.front());
        getAlls.erase(getAlls.begin());
        auto reply = getAllReply(entries);
        handler({}, reply);
        drain();
        return ns;
    }

    // Answers every pending GetStats: names in bins exist
    void answerGetStats(const std::set<std::string>& bins)
    {
        while (!getStats.empty())
        {
            auto [name, handler] = std::move(getStats.front());
            getStats.erase(getStats.begin());
            if (bins.contains(name))
            {
                handler({}, "");
            }
            else
            {
                handler(boost::system::errc::make_error_code(
                            boost::system::errc::no_such_file_or_directory),
                        "xyz.openbmc_project.Common.Error.ResourceNotFound");
            }
            drain();
        }
    }

    void load(const std::vector<LogEntry>& entries,
              const std::set<std::string>& bins = {})
    {
        requestReload();
        EXPECT_EQ(answerGetAll(entries), "Namespace.All");
        answerGetStats(bins);
        ASSERT_TRUE(state().loaded);
    }

    // The result fills in when the request is answered
    static std::shared_ptr<Result> query(const std::string& ns)
    {
        auto result = std::make_shared<Result>();
        getConditions(ns, [result](const boost::system::error_code& ec,
                                   const std::shared_ptr<const Entry>& entry) {
            result->called = true;
            result->ec = ec;
            if (entry)
            {
                for (const auto& r : entry->records)
                {
                    result->ids.emplace_back(r->id);
                }
            }
        });
        drain();
        return result;
    }

    sdbusplus::message_t addedSignal(const LogEntry& e)
    {
        return addedSignal(e.id, entryProps(e));
    }

    sdbusplus::message_t addedSignal(uint32_t id,
                                     const DBusPropertiesMap& props)
    {
        auto msg =
            message("/xyz/openbmc_project/logging",
                    "org.freedesktop.DBus.ObjectManager", "InterfacesAdded");
        msg.append(
            sdbusplus::object_path(pathKeyOf(id)),
            dbus::utility::DBusInterfacesMap{{std::string(entryIface), props}});
        seal(msg);
        return msg;
    }

    sdbusplus::message_t removedSignal(uint32_t id)
    {
        auto msg =
            message("/xyz/openbmc_project/logging",
                    "org.freedesktop.DBus.ObjectManager", "InterfacesRemoved");
        msg.append(sdbusplus::object_path(pathKeyOf(id)),
                   std::vector<std::string>{std::string(entryIface)});
        seal(msg);
        return msg;
    }

    sdbusplus::message_t changedSignal(uint32_t id,
                                       const DBusPropertiesMap& changed)
    {
        auto msg = message(pathKeyOf(id), "org.freedesktop.DBus.Properties",
                           "PropertiesChanged");
        msg.append(std::string(entryIface), changed,
                   std::vector<std::string>{});
        seal(msg);
        return msg;
    }

    sdbusplus::message_t ownerChangedSignal()
    {
        auto msg = message("/org/freedesktop/DBus", "org.freedesktop.DBus",
                           "NameOwnerChanged");
        msg.append(std::string("xyz.openbmc_project.Logging"),
                   std::string(":1.1"), std::string(":1.2"));
        seal(msg);
        return msg;
    }
};

using Ids = std::vector<std::string>;

TEST_F(ConditionsCacheTest, AnswersNamespacesFromTheCache)
{
    load({entry(1, "Critical", "GPU_0"), entry(2, "Warning"),
          entry(3, "Informational"), entry(4, "Critical", "NotABin")},
         {"GPU_0"});

    EXPECT_EQ(query("Namespace.All")->ids, (Ids{"1", "2", "4"}));
    EXPECT_EQ(query("GPU_0")->ids, (Ids{"1"}));
    auto other = query("GPU_9");
    EXPECT_FALSE(other->called); // waits for GetStats(GPU_9)
    answerGetStats({});          // not a bin: the default bin answers
    EXPECT_TRUE(other->called);
    EXPECT_EQ(other->ids, (Ids{"2", "4"}));
    EXPECT_TRUE(getAlls.empty());
}

TEST_F(ConditionsCacheTest, CachedRecordsMatchDirectRead)
{
    const std::vector<LogEntry> entries{entry(7, "Critical", "GPU_0"),
                                        entry(3, "Warning"),
                                        entry(12, "Critical", "", "GPU_1,x")};
    load(entries, {"GPU_0"});
    std::shared_ptr<const Entry> cached = cachedConditions("Namespace.All");

    std::shared_ptr<const Entry> direct;
    directQuery("Namespace.All",
                [&direct](const boost::system::error_code& ec,
                          const std::shared_ptr<const Entry>& e) {
                    EXPECT_FALSE(ec);
                    direct = e;
                });
    answerGetAll(entries);
    ASSERT_NE(direct, nullptr);
    ASSERT_EQ(cached->records.size(), direct->records.size());
    for (size_t i = 0; i < cached->records.size(); i++)
    {
        const ConditionRecord& c = *cached->records[i];
        const ConditionRecord& d = *direct->records[i];
        EXPECT_EQ(c.id, d.id);
        EXPECT_EQ(c.severity, d.severity);
        EXPECT_EQ(c.messageArgs, d.messageArgs);
        EXPECT_EQ(c.messageId, d.messageId);
        EXPECT_EQ(c.originOfCondition, d.originOfCondition);
        EXPECT_EQ(c.deviceName, d.deviceName);
        EXPECT_EQ(c.timestamp, d.timestamp);
    }
}

TEST_F(ConditionsCacheTest, SignalsKeepTheCacheCurrent)
{
    load({entry(1)});

    auto added = addedSignal(entry(2, "Warning"));
    onAdded(added);
    drain();
    EXPECT_EQ(query("Namespace.All")->ids, (Ids{"1", "2"}));

    auto removed = removedSignal(1);
    onRemoved(removed);
    drain();
    EXPECT_EQ(query("Namespace.All")->ids, (Ids{"2"}));

    // Resolved: dropped without a D-Bus call
    auto resolved = changedSignal(2, {{"Resolved", DbusVariantType(true)}});
    onChanged(resolved);
    drain();
    EXPECT_TRUE(getEntries.empty());
    EXPECT_EQ(query("Namespace.All")->ids, Ids{});

    // Unresolved again: read back
    auto unresolved = changedSignal(2, {{"Resolved", DbusVariantType(false)}});
    onChanged(unresolved);
    drain();
    ASSERT_EQ(getEntries.size(), 1U);
    EXPECT_EQ(getEntries[0].first, "/xyz/openbmc_project/logging/entry/2");
    getEntries[0].second({}, entryProps(entry(2, "Warning")));
    getEntries.clear();
    drain();
    EXPECT_EQ(query("Namespace.All")->ids, (Ids{"2"}));

    // Any other change: read back, here as Informational, so dropped
    auto severity = changedSignal(
        2, {{"Severity",
             DbusVariantType(std::string(
                 "xyz.openbmc_project.Logging.Entry.Level.Informational"))}});
    onChanged(severity);
    drain();
    ASSERT_EQ(getEntries.size(), 1U);
    getEntries[0].second({}, entryProps(entry(2, "Informational")));
    drain();
    EXPECT_EQ(query("Namespace.All")->ids, Ids{});
    EXPECT_TRUE(getAlls.empty());
}

TEST_F(ConditionsCacheTest, RestartDuringLoadIgnoresOldReply)
{
    requestReload();
    ASSERT_EQ(getAlls.size(), 1U);
    auto restart = ownerChangedSignal();
    onOwnerChanged(restart);

    answerGetAll(std::vector<LogEntry>{entry(1)}); // reply of the old owner
    EXPECT_FALSE(state().loaded);
    EXPECT_EQ(answerGetAll(std::vector<LogEntry>{entry(2)}), "Namespace.All");
    EXPECT_TRUE(state().loaded);
    EXPECT_EQ(query("Namespace.All")->ids, (Ids{"2"}));
}

TEST_F(ConditionsCacheTest, RestartDuringRefetchIgnoresOldReply)
{
    load({entry(1)});
    auto changed =
        changedSignal(1, {{"Message", DbusVariantType(std::string("new"))}});
    onChanged(changed);
    drain();
    ASSERT_EQ(getEntries.size(), 1U);
    auto restart = ownerChangedSignal();
    onOwnerChanged(restart);

    getEntries[0].second({}, entryProps(entry(5)));
    drain();
    EXPECT_FALSE(state().loaded);
    answerGetAll(std::vector<LogEntry>{entry(1)});
    EXPECT_EQ(query("Namespace.All")->ids, (Ids{"1"}));
}

TEST_F(ConditionsCacheTest, FailedRefetchReloads)
{
    load({entry(1), entry(2)});
    auto changed =
        changedSignal(1, {{"Message", DbusVariantType(std::string("new"))}});
    onChanged(changed);
    drain();
    ASSERT_EQ(getEntries.size(), 1U);
    getEntries[0].second(
        boost::system::errc::make_error_code(boost::system::errc::io_error),
        {});
    drain();
    EXPECT_FALSE(state().loaded);

    // Until the reload is answered, requests read D-Bus; no second reload
    auto direct = query("Namespace.All");
    ASSERT_EQ(getAlls.size(), 2U);
    EXPECT_EQ(answerGetAll(std::vector<LogEntry>{entry(1), entry(2)}),
              "Namespace.All"); // the reload
    EXPECT_TRUE(state().loaded);
    answerGetAll(std::vector<LogEntry>{entry(1), entry(2)});
    EXPECT_TRUE(direct->called);
    EXPECT_EQ(direct->ids, (Ids{"1", "2"}));
    EXPECT_EQ(query("Namespace.All")->ids, (Ids{"1", "2"}));
    EXPECT_TRUE(getAlls.empty());
}

TEST_F(ConditionsCacheTest, RequestsDuringFirstLoadQueueNoMoreLoads)
{
    requestReload();
    auto first = query("Namespace.All");
    auto second = query("GPU_0");
    ASSERT_EQ(getAlls.size(), 3U); // the load and two direct reads
    EXPECT_EQ(answerGetAll(std::vector<LogEntry>{entry(1)}), "Namespace.All");
    answerGetAll(std::vector<LogEntry>{entry(1)});
    answerGetAll(std::vector<LogEntry>{entry(1)});
    EXPECT_TRUE(first->called);
    EXPECT_TRUE(second->called);
    EXPECT_TRUE(state().loaded);
    EXPECT_TRUE(getAlls.empty());
}

TEST_F(ConditionsCacheTest, GetStatsFailureLeavesCacheUnloaded)
{
    requestReload();
    answerGetAll(std::vector<LogEntry>{entry(1, "Critical", "GPU_0")});
    ASSERT_EQ(getStats.size(), 1U);
    getStats[0].second(
        boost::system::errc::make_error_code(boost::system::errc::io_error),
        "org.freedesktop.DBus.Error.NoReply");
    getStats.clear();
    drain();
    EXPECT_FALSE(state().loaded);
    EXPECT_FALSE(state().isBin.contains("GPU_0"));
    query("Namespace.All");
    EXPECT_EQ(getAlls.size(), 2U); // a reload and a direct read
}

TEST_F(ConditionsCacheTest, RestartDuringGetStatsDropsTheRecord)
{
    load({entry(1)});
    auto added = addedSignal(entry(2, "Critical", "GPU_5"));
    onAdded(added);
    drain();
    ASSERT_EQ(getStats.size(), 1U);
    auto restart = ownerChangedSignal();
    onOwnerChanged(restart);
    answerGetStats({"GPU_5"});
    EXPECT_TRUE(state().recs.empty());
    EXPECT_FALSE(state().isBin.contains("GPU_5"));
}

TEST_F(ConditionsCacheTest, DevicePageIgnoresMissingLoggingWhileBooting)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    asyncResp->res.jsonValue["Status"]["Conditions"] = nlohmann::json::array();
    handleDeviceServiceConditions(asyncResp, "GPU_0");
    ASSERT_EQ(getAlls.size(), 2U); // a load and the direct read
    sdbusplus::message_t noReply;
    getAlls[1].second(boost::system::errc::make_error_code(
                          boost::system::errc::no_such_device_or_address),
                      noReply);
    EXPECT_EQ(asyncResp->res.result(), boost::beast::http::status::ok);
}

TEST_F(ConditionsCacheTest, SkipsEntriesThatAreNoConditions)
{
    DBusPropertiesMap noData = entryProps(entry(2));
    setProperty(noData, "AdditionalData", std::nullopt);
    requestReload();
    answerGetAll(std::vector<DBusPropertiesMap>{entryProps(entry(1)), noData,
                                                entryProps(entry(3, "Error"))});
    EXPECT_TRUE(state().loaded);
    EXPECT_EQ(query("Namespace.All")->ids, (Ids{"1"}));
}

struct BadProperty
{
    std::string name;
    std::optional<DbusVariantType> value;
};

class ConditionsCacheBadEntryTest :
    public ConditionsCacheTest,
    public ::testing::WithParamInterface<BadProperty>
{};

// A wrong-typed property, or a missing Id, Message or Severity, fails the
// request with 500 instead of dropping the condition
TEST_P(ConditionsCacheBadEntryTest, BadEntryIsInternalError)
{
    DBusPropertiesMap bad = entryProps(entry(2));
    setProperty(bad, GetParam().name, GetParam().value);
    const std::vector<DBusPropertiesMap> entries{entryProps(entry(1)), bad};

    requestReload();
    answerGetAll(entries);
    EXPECT_FALSE(state().loaded);
    EXPECT_TRUE(state().disabled);

    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    asyncResp->res.jsonValue["Conditions"] = nlohmann::json::array();
    handleServiceConditionsURI(asyncResp);
    drain();
    ASSERT_EQ(getAlls.size(), 1U); // read directly, no reload
    answerGetAll(entries);
    EXPECT_EQ(asyncResp->res.result(),
              boost::beast::http::status::internal_server_error);
}

INSTANTIATE_TEST_SUITE_P(
    Properties, ConditionsCacheBadEntryTest,
    ::testing::Values(
        BadProperty{"Id", DbusVariantType(std::string("2"))},
        BadProperty{"Severity", DbusVariantType(uint32_t{1})},
        BadProperty{"Message", DbusVariantType(true)},
        BadProperty{"AdditionalData", DbusVariantType(std::string("x"))},
        BadProperty{"Timestamp", DbusVariantType(std::string("now"))},
        BadProperty{"Resolved", DbusVariantType(std::string("no"))},
        BadProperty{"Id", std::nullopt}, BadProperty{"Message", std::nullopt},
        BadProperty{"Severity", std::nullopt}));

TEST_F(ConditionsCacheTest, BadEntryFromSignalSwitchesCacheOff)
{
    load({entry(1)});
    DBusPropertiesMap bad = entryProps(entry(2));
    setProperty(bad, "Timestamp", DbusVariantType(std::string("now")));
    auto added = addedSignal(2, bad);
    onAdded(added);
    drain();
    EXPECT_TRUE(state().disabled);
    auto result = query("Namespace.All");
    EXPECT_FALSE(result->called);
    EXPECT_EQ(getAlls.size(), 1U);
}

TEST_F(ConditionsCacheTest, OverSizeLimitUsesDirectReads)
{
    std::vector<LogEntry> entries;
    for (uint32_t id = 1; id <= 1200; id++)
    {
        entries.push_back(entry(id, "Critical", "", std::string(1000, 'a')));
    }
    requestReload();
    answerGetAll(entries);
    EXPECT_TRUE(state().disabled);
    EXPECT_TRUE(state().recs.empty());

    auto result = std::make_shared<Result>();
    getConditions("Namespace.All",
                  [result](const boost::system::error_code& ec,
                           const std::shared_ptr<const Entry>& e) {
                      result->called = true;
                      result->ec = ec;
                      result->ids.resize(e->records.size());
                  });
    ASSERT_EQ(getAlls.size(), 1U); // read directly, no reload
    answerGetAll(entries);
    EXPECT_TRUE(result->called);
    EXPECT_FALSE(result->ec);
    EXPECT_EQ(result->ids.size(), 1200U);

    // A logging restart turns the cache back on
    auto restart = ownerChangedSignal();
    onOwnerChanged(restart);
    EXPECT_FALSE(state().disabled);
    EXPECT_EQ(answerGetAll(std::vector<LogEntry>{entry(1)}), "Namespace.All");
    EXPECT_TRUE(state().loaded);
}

} // namespace
} // namespace redfish::conditions_utils::conditions_cache
