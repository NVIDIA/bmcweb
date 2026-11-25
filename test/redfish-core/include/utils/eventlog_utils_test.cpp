// SPDX-License-Identifier: Apache-2.0
#include "utils/eventlog_utils.hpp"
#include "utils/json_utils.hpp"

#include <nlohmann/json.hpp>

#include <cstddef>
#include <string>
#include <utility>

#include <gtest/gtest.h>

namespace redfish::eventlog_utils
{
namespace
{

nlohmann::json::object_t frame()
{
    nlohmann::json::object_t f;
    f["@odata.type"] = "#LogEntryCollection.LogEntryCollection";
    f["@odata.id"] = "/redfish/v1/Systems/system/LogServices/EventLog/Entries";
    f["Name"] = "System Event Log Entries";
    f["Description"] = "Collection of System Event Log Entries";
    return f;
}

// What completeResponseFields() sends for the collection built as a tree.
std::string asTree(nlohmann::json::array_t entries)
{
    nlohmann::json::object_t f = frame();
    json_util::sortJsonArrayByKey(entries, "Id");
    f["Members@odata.count"] = entries.size();
    f["Members"] = std::move(entries);
    return nlohmann::json(std::move(f))
        .dump(2, ' ', true, nlohmann::json::error_handler_t::replace);
}

std::string asText(const nlohmann::json::array_t& entries)
{
    LogEntryTexts members;
    for (const nlohmann::json& e : entries)
    {
        addLogEntryText(members, e);
    }
    return logEntryCollectionToText(frame(), members);
}

nlohmann::json entry(const std::string& id, const std::string& message)
{
    nlohmann::json e;
    e["@odata.id"] =
        "/redfish/v1/Systems/system/LogServices/EventLog/Entries/" + id;
    e["@odata.type"] = "#LogEntry.v1_15_0.LogEntry";
    e["Id"] = id;
    e["Message"] = message;
    e["Resolved"] = false;
    e["Severity"] = "Critical";
    e["MessageArgs"] = nlohmann::json::array({"GPU_0", "12"});
    e["Links"]["OriginOfCondition"]["@odata.id"] =
        "/redfish/v1/Chassis/HGX_GPU_0";
    e["Oem"]["Nvidia"]["@odata.type"] = "#NvidiaLogEntry.v1_3_0.NvidiaLogEntry";
    e["Oem"]["Nvidia"]["Device"] = "GPU_0";
    e["Oem"]["Nvidia"]["Empty"] = nlohmann::json::object();
    e["Oem"]["Nvidia"]["None"] = nlohmann::json::array();
    e["Count"] = 42;
    return e;
}

TEST(LogEntryCollectionToText, EmptyIsSameAsTree)
{
    EXPECT_EQ(asText({}), asTree({}));
}

TEST(LogEntryCollectionToText, OneEntryIsSameAsTree)
{
    nlohmann::json::array_t entries{entry("1", "Started")};
    EXPECT_EQ(asText(entries), asTree(entries));
}

TEST(LogEntryCollectionToText, ManyEntriesAreSortedAndSameAsTree)
{
    nlohmann::json::array_t entries;
    // Ids that sort differently as text and as numbers, and duplicates.
    for (const char* id : {"10", "2", "1", "100", "9", "2", "11", "3"})
    {
        entries.emplace_back(entry(id, std::string("Entry ") + id));
    }
    EXPECT_EQ(asText(entries), asTree(entries));
}

TEST(LogEntryCollectionToText, EntriesOverSeveralBlocksAreSameAsTree)
{
    nlohmann::json::array_t entries;
    for (size_t i = 0; i < 600; i++)
    {
        // Ids out of order, ~1.3 KB each: about three 256 KiB blocks.
        std::string id = std::to_string(((i * 7919) % 600) + 1);
        entries.emplace_back(
            entry(id, std::string(1200, static_cast<char>('a' + (i % 26)))));
    }
    EXPECT_EQ(asText(entries), asTree(entries));
}

TEST(LogEntryCollectionToText, EscapedTextIsSameAsTree)
{
    nlohmann::json::array_t entries{
        entry("1", "quote \" backslash \\ newline \n tab \t"),
        entry("2", "control \x01 unicode \xc3\xa9 \xe2\x82\xac"),
        entry("3", "invalid utf-8 \xff\xfe end"),
    };
    EXPECT_EQ(asText(entries), asTree(entries));
}

TEST(LogEntryCollectionToText, EntriesWithoutIdSortFirstAsInTree)
{
    nlohmann::json noId = entry("5", "no id");
    noId.erase("Id");
    nlohmann::json numberId = entry("6", "number id");
    numberId["Id"] = 6;
    nlohmann::json::array_t entries{entry("2", "b"), noId, entry("1", "a"),
                                    numberId};
    EXPECT_EQ(asText(entries), asTree(entries));
}

} // namespace
} // namespace redfish::eventlog_utils
