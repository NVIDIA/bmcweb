// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright OpenBMC Authors
// SPDX-FileCopyrightText: Copyright 2018 Intel Corporation
#pragma once

#include "bmcweb_config.h"

#include "async_resp.hpp"
#include "dbus_object_walk.hpp"
#include "dbus_utility.hpp"
#include "error_messages.hpp"
#include "event_log.hpp"
#include "generated/enums/log_service.hpp"
#include "http_request.hpp"
#include "http_response.hpp"
#include "http_utility.hpp"
#include "human_sort.hpp"
#include "io_context_singleton.hpp"
#include "logging.hpp"
#include "registries.hpp"
#include "str_utility.hpp"
#include "utils/dbus_event_log_entry.hpp"
#include "utils/dbus_utils.hpp"
#include "utils/etag_utils.hpp"
#include "utils/json_utils.hpp"
#include "utils/log_services_utils.hpp"
#include "utils/query_param.hpp"
#include "utils/time_utils.hpp"

#include <asm-generic/errno.h>

#ifdef HAVE_ZSTD
#include <zstd.h>
#endif

#include <boost/asio/post.hpp>
#include <boost/beast/http/field.hpp>
#include <boost/beast/http/status.hpp>
#include <boost/url/format.hpp>
#include <sdbusplus/message/native_types.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <format>
#include <fstream>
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
// NVIDIA code starts here
// NOLINTNEXTLINE(readability-redundant-declaration)
void dBusEventLogEntryGetAdditionalInfo(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    DbusEventLogEntry& entry, nlohmann::json& objectToFillOut);
// NVIDIA code ends here

namespace eventlog_utils
{

constexpr const char* rfSystemsStr = "Systems";
constexpr const char* rfManagersStr = "Managers";

enum class LogServiceParentCollection
{
    Systems,
    Managers
};

inline std::string logServiceParentCollectionToString(
    LogServiceParentCollection collection)
{
    std::string collectionStr;
    switch (collection)
    {
        case LogServiceParentCollection::Managers:
            collectionStr = rfManagersStr;
            break;
        case LogServiceParentCollection::Systems:
            collectionStr = rfSystemsStr;
            break;
        default:
            BMCWEB_LOG_ERROR("Unable to stringify bmcweb eventlog location");
            break;
    }
    return collectionStr;
}

inline std::string_view getMemberIdFromParentCollection(
    LogServiceParentCollection collection)
{
    std::string_view memberId;

    switch (collection)
    {
        case LogServiceParentCollection::Managers:
            memberId = BMCWEB_REDFISH_MANAGER_URI_NAME;
            break;
        case LogServiceParentCollection::Systems:
            memberId = BMCWEB_REDFISH_SYSTEM_URI_NAME;
            break;
        default:
            BMCWEB_LOG_ERROR(
                "Unable to stringify bmcweb eventlog location childId");
            break;
    }
    return memberId;
}

inline std::string getLogEntryDescriptorFromParentCollection(
    LogServiceParentCollection collection)
{
    std::string descriptor;
    switch (collection)
    {
        case LogServiceParentCollection::Managers:
            descriptor = "Manager";
            break;
        case LogServiceParentCollection::Systems:
            descriptor = "System";
            break;
        default:
            BMCWEB_LOG_ERROR("Unable to get Log Entry descriptor");
            break;
    }
    return descriptor;
}

inline void handleSystemsAndManagersEventLogServiceGet(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    LogServiceParentCollection collection)
{
    const std::string collectionStr =
        logServiceParentCollectionToString(collection);
    const std::string_view memberId =
        getMemberIdFromParentCollection(collection);
    const std::string logEntryDescriptor =
        getLogEntryDescriptorFromParentCollection(collection);

    if (collectionStr.empty() || memberId.empty() || logEntryDescriptor.empty())
    {
        messages::internalError(asyncResp->res);
        return;
    }

    asyncResp->res.jsonValue["@odata.id"] = boost::urls::format(
        "/redfish/v1/{}/{}/LogServices/EventLog", collectionStr, memberId);
    asyncResp->res.jsonValue["@odata.type"] = "#LogService.v1_2_0.LogService";
    asyncResp->res.jsonValue["Name"] = "Event Log Service";
    asyncResp->res.jsonValue["Description"] =
        std::format("{} Event Log Service", logEntryDescriptor);
    asyncResp->res.jsonValue["Id"] = "EventLog";
    asyncResp->res.jsonValue["OverWritePolicy"] =
        log_service::OverWritePolicy::WrapsWhenFull;

    std::pair<std::string, std::string> redfishDateTimeOffset =
        redfish::time_utils::getDateTimeOffsetNow();

    asyncResp->res.jsonValue["DateTime"] = redfishDateTimeOffset.first;
    asyncResp->res.jsonValue["DateTimeLocalOffset"] =
        redfishDateTimeOffset.second;

    asyncResp->res.jsonValue["Entries"]["@odata.id"] =
        boost::urls::format("/redfish/v1/{}/{}/LogServices/EventLog/Entries",
                            collectionStr, memberId);
    asyncResp->res.jsonValue["Actions"]["#LogService.ClearLog"]["target"]

        = boost::urls::format(
            "/redfish/v1/{}/{}/LogServices/EventLog/Actions/LogService.ClearLog",
            collectionStr, memberId);
    etag_utils::setEtagOmitDateTimeHandler(asyncResp);
}

/*
 * Journal EventLog utilities
 * */

inline bool getRedfishLogFiles(
    std::vector<std::filesystem::path>& redfishLogFiles)
{
    static const std::filesystem::path redfishLogDir = "/var/log";
    static const std::string redfishLogFilename = "redfish";

    // Loop through the directory looking for redfish log files
    for (const std::filesystem::directory_entry& dirEnt :
         std::filesystem::directory_iterator(redfishLogDir))
    {
        // If we find a redfish log file, save the path
        std::string filename = dirEnt.path().filename();
        if (filename.starts_with(redfishLogFilename))
        {
            redfishLogFiles.emplace_back(redfishLogDir / filename);
        }
    }
    // As the log files rotate, they are appended with a ".#" that is higher for
    // the older logs. Since we don't expect more than 10 log files, we
    // can just sort the list to get them in order from newest to oldest
    std::ranges::sort(redfishLogFiles);

    return !redfishLogFiles.empty();
}

enum class LogParseError
{
    success,
    parseFailed,
    messageIdNotInRegistry,
};

static LogParseError fillEventLogEntryJson(
    const std::string& logEntryID, const std::string& logEntry,
    nlohmann::json::object_t& logEntryJson, const std::string& collectionStr,
    const std::string_view memberId, const std::string& logEntryDescriptor)
{
    // The redfish log format is "<Timestamp> <MessageId>,<MessageArgs>"
    // First get the Timestamp
    size_t space = logEntry.find_first_of(' ');
    if (space == std::string::npos)
    {
        return LogParseError::parseFailed;
    }
    std::string timestamp = logEntry.substr(0, space);
    // Then get the log contents
    size_t entryStart = logEntry.find_first_not_of(' ', space);
    if (entryStart == std::string::npos)
    {
        return LogParseError::parseFailed;
    }
    std::string_view entry(logEntry);
    entry.remove_prefix(entryStart);
    // Use split to separate the entry into its fields
    std::vector<std::string> logEntryFields;
    bmcweb::split(logEntryFields, entry, ',');
    // We need at least a MessageId to be valid
    auto logEntryIter = logEntryFields.begin();
    if (logEntryIter == logEntryFields.end())
    {
        return LogParseError::parseFailed;
    }
    std::string& messageID = *logEntryIter;

    std::optional<registries::MessageId> msgComponents =
        registries::getMessageComponents(messageID);
    if (!msgComponents)
    {
        return LogParseError::parseFailed;
    }

    std::optional<registries::RegistryEntryRef> registry =
        registries::getRegistryFromPrefix(msgComponents->registryName);
    if (!registry)
    {
        return LogParseError::messageIdNotInRegistry;
    }

    // Get the Message from the MessageKey and RegistryEntries
    const registries::Message* message = registries::getMessageFromRegistry(
        msgComponents->messageKey, registry->get().entries);

    logEntryIter++;
    if (message == nullptr)
    {
        BMCWEB_LOG_WARNING("Log entry not found in registry: {}", logEntry);
        return LogParseError::messageIdNotInRegistry;
    }

    const unsigned int& versionMajor = registry->get().header.versionMajor;
    const unsigned int& versionMinor = registry->get().header.versionMinor;

    std::vector<std::string_view> messageArgs(logEntryIter,
                                              logEntryFields.end());
    messageArgs.resize(message->numberOfArgs);

    std::string msg =
        redfish::registries::fillMessageArgs(messageArgs, message->message);
    if (msg.empty())
    {
        return LogParseError::parseFailed;
    }

    // Get the Created time from the timestamp. The log timestamp is in RFC3339
    // format which matches the Redfish format except for the
    // fractional seconds between the '.' and the '+', so just remove them.
    std::size_t dot = timestamp.find_first_of('.');
    std::size_t plus = timestamp.find_first_of('+');
    if (dot != std::string::npos && plus != std::string::npos)
    {
        timestamp.erase(dot, plus - dot);
    }

    // Fill in the log entry with the gathered data
    logEntryJson["@odata.type"] = "#LogEntry.v1_9_0.LogEntry";
    logEntryJson["@odata.id"] =
        boost::urls::format("/redfish/v1/{}/{}/LogServices/EventLog/Entries/{}",
                            collectionStr, memberId, logEntryID);
    logEntryJson["Name"] =
        std::format("{} Event Log Entry", logEntryDescriptor);
    logEntryJson["Id"] = logEntryID;
    logEntryJson["Message"] = std::move(msg);
    logEntryJson["MessageId"] =
        std::format("{}.{}.{}.{}", msgComponents->registryName, versionMajor,
                    versionMinor, msgComponents->messageKey);
    logEntryJson["MessageArgs"] = messageArgs;
    logEntryJson["EntryType"] = "Event";
    logEntryJson["Severity"] = message->messageSeverity;
    logEntryJson["Created"] = std::move(timestamp);
    return LogParseError::success;
}

inline void handleSystemsAndManagersLogServiceEventLogLogEntryCollection(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    query_param::Query& delegatedQuery, LogServiceParentCollection collection)
{
    size_t top = delegatedQuery.top.value_or(query_param::Query::maxTop);
    size_t skip = delegatedQuery.skip.value_or(0);

    const std::string collectionStr =
        logServiceParentCollectionToString(collection);
    const std::string_view memberId =
        getMemberIdFromParentCollection(collection);
    const std::string logEntryDescriptor =
        getLogEntryDescriptorFromParentCollection(collection);

    if (collectionStr.empty() || memberId.empty() || logEntryDescriptor.empty())
    {
        messages::internalError(asyncResp->res);
        return;
    }

    // Collections don't include the static data added by SubRoute
    // because it has a duplicate entry for members
    asyncResp->res.jsonValue["@odata.type"] =
        "#LogEntryCollection.LogEntryCollection";
    asyncResp->res.jsonValue["@odata.id"] =
        boost::urls::format("/redfish/v1/{}/{}/LogServices/EventLog/Entries",
                            collectionStr, memberId);
    asyncResp->res.jsonValue["Name"] =
        std::format("{} Event Log Entries", logEntryDescriptor);
    asyncResp->res.jsonValue["Description"] =
        std::format("Collection of {} Event Log Entries", logEntryDescriptor);

    nlohmann::json& logEntryArray = asyncResp->res.jsonValue["Members"];
    logEntryArray = nlohmann::json::array();
    // Go through the log files and create a unique ID for each
    // entry
    std::vector<std::filesystem::path> redfishLogFiles;
    getRedfishLogFiles(redfishLogFiles);
    uint64_t entryCount = 0;
    std::string logEntry;

    // Oldest logs are in the last file, so start there and loop
    // backwards
    event_log::UniqueEntryIDState state;
    for (auto it = redfishLogFiles.rbegin(); it < redfishLogFiles.rend(); it++)
    {
        std::ifstream logStream(*it);
        if (!logStream.is_open())
        {
            continue;
        }

        // Reset the unique ID on the first entry
        while (std::getline(logStream, logEntry))
        {
            std::string idStr;
            if (!event_log::getUniqueEntryID(state, logEntry, idStr))
            {
                continue;
            }

            nlohmann::json::object_t bmcLogEntry;
            LogParseError status = fillEventLogEntryJson(
                idStr, logEntry, bmcLogEntry, collectionStr, memberId,
                logEntryDescriptor);
            if (status == LogParseError::messageIdNotInRegistry)
            {
                continue;
            }
            if (status != LogParseError::success)
            {
                messages::internalError(asyncResp->res);
                return;
            }

            entryCount++;
            // Handle paging using skip (number of entries to skip from the
            // start) and top (number of entries to display)
            if (entryCount <= skip || entryCount > skip + top)
            {
                continue;
            }

            logEntryArray.emplace_back(std::move(bmcLogEntry));
        }
    }
    asyncResp->res.jsonValue["Members@odata.count"] = entryCount;
    if (skip + top < entryCount)
    {
        asyncResp->res.jsonValue["Members@odata.nextLink"] =
            boost::urls::format(
                "/redfish/v1/{}/{}/LogServices/EventLog/Entries?$skip={}",
                collectionStr, memberId, std::to_string(skip + top));
    }
}

inline void handleSystemsAndManagersLogServiceEventLogEntriesGet(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& param, LogServiceParentCollection collection)
{
    const std::string& targetID = param;

    const std::string collectionStr =
        logServiceParentCollectionToString(collection);
    const std::string_view memberId =
        getMemberIdFromParentCollection(collection);
    const std::string logEntryDescriptor =
        getLogEntryDescriptorFromParentCollection(collection);

    if (collectionStr.empty() || memberId.empty() || logEntryDescriptor.empty())
    {
        messages::internalError(asyncResp->res);
        return;
    }

    // Go through the log files and check the unique ID for each
    // entry to find the target entry
    std::vector<std::filesystem::path> redfishLogFiles;
    getRedfishLogFiles(redfishLogFiles);
    std::string logEntry;

    // Oldest logs are in the last file, so start there and loop
    // backwards
    event_log::UniqueEntryIDState state;
    for (auto it = redfishLogFiles.rbegin(); it < redfishLogFiles.rend(); it++)
    {
        std::ifstream logStream(*it);
        if (!logStream.is_open())
        {
            continue;
        }

        // Reset the unique ID on the first entry
        while (std::getline(logStream, logEntry))
        {
            std::string idStr;
            if (!event_log::getUniqueEntryID(state, logEntry, idStr))
            {
                continue;
            }

            if (idStr == targetID)
            {
                nlohmann::json::object_t bmcLogEntry;
                LogParseError status = fillEventLogEntryJson(
                    idStr, logEntry, bmcLogEntry, collectionStr, memberId,
                    logEntryDescriptor);
                if (status != LogParseError::success)
                {
                    messages::internalError(asyncResp->res);
                    return;
                }
                asyncResp->res.jsonValue.update(bmcLogEntry);
                return;
            }
        }
    }
    // Requested ID was not found
    messages::resourceNotFound(asyncResp->res, "LogEntry", targetID);
}

inline void handleSystemsAndManagersLogServicesEventLogActionsClearPost(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp)
{
    // Clear the EventLog by deleting the log files
    std::vector<std::filesystem::path> redfishLogFiles;
    if (getRedfishLogFiles(redfishLogFiles))
    {
        for (const std::filesystem::path& file : redfishLogFiles)
        {
            std::error_code ec;
            std::filesystem::remove(file, ec);
        }
    }

    // Reload rsyslog so it knows to start new log files
    dbus::utility::async_method_call(
        asyncResp,
        [asyncResp](const boost::system::error_code& ec) {
            if (ec)
            {
                BMCWEB_LOG_ERROR("Failed to reload rsyslog: {}", ec);
                messages::internalError(asyncResp->res);
                return;
            }

            messages::success(asyncResp->res);
        },
        "org.freedesktop.systemd1", "/org/freedesktop/systemd1",
        "org.freedesktop.systemd1.Manager", "ReloadUnit", "rsyslog.service",
        "replace");
}

/*
 * DBus EventLog utilities
 * */

inline std::optional<bool> getProviderNotifyAction(const std::string& notify)
{
    std::optional<bool> notifyAction;
    if (notify == "xyz.openbmc_project.Logging.Entry.Notify.Notify")
    {
        notifyAction = true;
    }
    else if (notify == "xyz.openbmc_project.Logging.Entry.Notify.Inhibit")
    {
        notifyAction = false;
    }

    return notifyAction;
}

inline std::string translateSeverityDbusToRedfish(const std::string& s)
{
    if ((s == "xyz.openbmc_project.Logging.Entry.Level.Alert") ||
        (s == "xyz.openbmc_project.Logging.Entry.Level.Critical") ||
        (s == "xyz.openbmc_project.Logging.Entry.Level.Emergency") ||
        (s == "xyz.openbmc_project.Logging.Entry.Level.Error"))
    {
        return "Critical";
    }
    if ((s == "xyz.openbmc_project.Logging.Entry.Level.Debug") ||
        (s == "xyz.openbmc_project.Logging.Entry.Level.Informational") ||
        (s == "xyz.openbmc_project.Logging.Entry.Level.Notice"))
    {
        return "OK";
    }
    if (s == "xyz.openbmc_project.Logging.Entry.Level.Warning")
    {
        return "Warning";
    }
    return "";
}

inline void fillEventLogLogEntryFromDbusLogEntry(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    DbusEventLogEntry& entry, nlohmann::json& objectToFillOut,
    const std::string& collectionStr, const std::string_view memberId,
    const std::string& logEntryDescriptor)
{
    objectToFillOut["@odata.type"] = "#LogEntry.v1_9_0.LogEntry";
    objectToFillOut["@odata.id"] =
        boost::urls::format("/redfish/v1/{}/{}/LogServices/EventLog/Entries/{}",
                            collectionStr, memberId, std::to_string(entry.Id));
    objectToFillOut["Name"] =
        std::format("{} Event Log Entry", logEntryDescriptor);
    objectToFillOut["Id"] = std::to_string(entry.Id);
    objectToFillOut["Message"] = entry.Message;
    objectToFillOut["Resolved"] = entry.Resolved;
    std::optional<bool> notifyAction =
        getProviderNotifyAction(entry.ServiceProviderNotify);
    if (notifyAction)
    {
        objectToFillOut["ServiceProviderNotified"] = *notifyAction;
    }
    if ((entry.Resolution != nullptr) && !entry.Resolution->empty())
    {
        objectToFillOut["Resolution"] = *entry.Resolution;
    }
    objectToFillOut["EntryType"] = "Event";
    objectToFillOut["Severity"] =
        translateSeverityDbusToRedfish(entry.Severity);
    objectToFillOut["Created"] =
        redfish::time_utils::getDateTimeUintMs(entry.Timestamp);
    objectToFillOut["Modified"] =
        redfish::time_utils::getDateTimeUintMs(entry.UpdateTimestamp);
    if (entry.Path != nullptr)
    {
        objectToFillOut["AdditionalDataURI"] = boost::urls::format(
            "/redfish/v1/{}/{}/LogServices/EventLog/Entries/{}/attachment",
            collectionStr, memberId, std::to_string(entry.Id));
    }

    // NVIDIA code starts here
    dBusEventLogEntryGetAdditionalInfo(asyncResp, entry, objectToFillOut);
    // NVIDIA code ends here
}

inline bool appendLogEntryFromObject(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    nlohmann::json::array_t& entriesArray,
    const dbus::utility::DBusInterfacesMap& interfaces,
    const std::string& collectionStr, const std::string_view memberId,
    const std::string& logEntryDescriptor)
{
    auto isEntry = std::ranges::find_if(interfaces, [](const auto& object) {
        return object.first == "xyz.openbmc_project.Logging.Entry";
    });
    if (isEntry == interfaces.end())
    {
        return true;
    }
    dbus::utility::DBusPropertiesMap propsFlattened;
    for (const auto& interfaceMap : interfaces)
    {
        for (const auto& propertyMap : interfaceMap.second)
        {
            propsFlattened.emplace_back(propertyMap.first, propertyMap.second);
        }
    }
    std::optional<DbusEventLogEntry> optEntry =
        fillDbusEventLogEntryFromPropertyMap(propsFlattened);
    if (!optEntry.has_value())
    {
        messages::internalError(asyncResp->res);
        return false;
    }
    fillEventLogLogEntryFromDbusLogEntry(
        asyncResp, *optEntry, entriesArray.emplace_back(), collectionStr,
        memberId, logEntryDescriptor);
    return true;
}

inline void afterLogEntriesGetManagedObjects(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& collectionStr, const std::string_view memberId,
    const std::string& logEntryDescriptor, const boost::system::error_code& ec,
    sdbusplus::message_t& msg)
{
    if (ec)
    {
        if (ec.value() == EBADR || ec == boost::system::errc::host_unreachable)
        {
            BMCWEB_LOG_DEBUG(
                "EventLog entry collection unavailable on DBus, returning empty collection: {}",
                ec);
            asyncResp->res.jsonValue["Members@odata.count"] = 0;
            asyncResp->res.jsonValue["Members"] = nlohmann::json::array();
            return;
        }
        BMCWEB_LOG_ERROR("getLogEntriesIfaceData resp_handler got error {}",
                         ec);
        messages::internalError(asyncResp->res);
        return;
    }
    nlohmann::json::array_t entriesArray;
    bool entryOk = true;
    bool parsed = dbus::utility::forEachManagedObject(
        msg, [&](const sdbusplus::object_path& /*path*/,
                 const dbus::utility::DBusInterfacesMap& interfaces) {
            entryOk = appendLogEntryFromObject(asyncResp, entriesArray,
                                               interfaces, collectionStr,
                                               memberId, logEntryDescriptor);
            return entryOk;
        });
    if (!entryOk)
    {
        return;
    }
    if (!parsed)
    {
        messages::internalError(asyncResp->res);
        return;
    }

    redfish::json_util::sortJsonArrayByKey(entriesArray, "Id");
    asyncResp->res.jsonValue["Members@odata.count"] = entriesArray.size();
    asyncResp->res.jsonValue["Members"] = std::move(entriesArray);
}

inline bool canWriteJsonText(const crow::Request& req,
                             const bmcweb::AsyncResp& asyncResp)
{
    using http_helpers::ContentType;
    constexpr std::array<ContentType, 3> allowed{
        ContentType::CBOR, ContentType::JSON, ContentType::HTML};
    const ContentType preferred = http_helpers::getPreferredContentType(
        req.getHeaderValue(boost::beast::http::field::accept), allowed);
    return asyncResp.res.isSentToClient() && req.url().params().empty() &&
           asyncResp.res.jsonValue.empty() && preferred != ContentType::HTML &&
           preferred != ContentType::CBOR;
}

// LogEntry texts, kept in a few large blocks (not one string each) so the
// heap does not fragment; full blocks are compressed
struct LogEntryTexts
{
    struct Entry
    {
        // nullopt sorts first, as in json_util::objectKeyCmp
        std::optional<std::string> id;
        size_t block = 0;
        size_t begin = 0;
        size_t size = 0;
    };
    struct Block
    {
        std::string data;
        size_t plainSize = 0; // set once the block is full
        bool packed = false;
    };
    std::vector<Block> blocks;
    std::vector<Entry> entries;
};

inline void sealLogEntryBlock(LogEntryTexts& texts)
{
    if (texts.blocks.empty() || texts.blocks.back().plainSize != 0)
    {
        return;
    }
    LogEntryTexts::Block& block = texts.blocks.back();
    block.plainSize = block.data.size();
#ifdef HAVE_ZSTD
    std::string packed(ZSTD_compressBound(block.data.size()), '\0');
    size_t size = ZSTD_compress(packed.data(), packed.size(), block.data.data(),
                                block.data.size(), 1);
    if (ZSTD_isError(size) == 0)
    {
        packed.resize(size);
        packed.shrink_to_fit();
        block.data = std::move(packed);
        block.packed = true;
        return;
    }
#endif
    block.data.shrink_to_fit();
}

inline std::string_view logEntryText(
    const LogEntryTexts& texts, const LogEntryTexts::Entry& entry,
    std::pair<std::optional<size_t>, std::string>& cache)
{
    const LogEntryTexts::Block& block = texts.blocks[entry.block];
    if (!block.packed)
    {
        return std::string_view(block.data).substr(entry.begin, entry.size);
    }
#ifdef HAVE_ZSTD
    if (cache.first != entry.block)
    {
        cache.second.resize(block.plainSize);
        size_t size = ZSTD_decompress(cache.second.data(), cache.second.size(),
                                      block.data.data(), block.data.size());
        if (ZSTD_isError(size) != 0 || size != block.plainSize)
        {
            BMCWEB_LOG_CRITICAL("Unpacking a LogEntry block failed");
            cache.first = std::nullopt;
            return {};
        }
        cache.first = entry.block;
    }
    return std::string_view(cache.second).substr(entry.begin, entry.size);
#else
    return {};
#endif
}

inline void addLogEntryText(LogEntryTexts& texts, const nlohmann::json& entry)
{
    LogEntryTexts::Entry& out = texts.entries.emplace_back();
    auto idIt = entry.find("Id");
    if (idIt != entry.end())
    {
        const std::string* id = idIt->get_ptr<const std::string*>();
        if (id != nullptr)
        {
            out.id = *id;
        }
    }
    std::string text =
        entry.dump(2, ' ', true, nlohmann::json::error_handler_t::replace);
    out.size = text.size() +
               (4 * static_cast<size_t>(std::ranges::count(text, '\n')));
    constexpr size_t blockSize = size_t{64} * 1024;
    if (texts.blocks.empty() || texts.blocks.back().plainSize != 0 ||
        texts.blocks.back().data.capacity() - texts.blocks.back().data.size() <
            out.size)
    {
        sealLogEntryBlock(texts);
        texts.blocks.emplace_back().data.reserve(std::max(blockSize, out.size));
    }
    std::string& block = texts.blocks.back().data;
    out.block = texts.blocks.size() - 1;
    out.begin = block.size();
    for (char c : text)
    {
        block += c;
        if (c == '\n')
        {
            block += "    ";
        }
    }
}

// Byte for byte what completeResponseFields() makes of the tree
inline std::string collectionToText(nlohmann::json::object_t&& collection,
                                    LogEntryTexts& texts)
{
    sealLogEntryBlock(texts);
    const std::vector<LogEntryTexts::Entry>& members = texts.entries;
    constexpr std::string_view placeholder = "\"@@Members@@\"";
    collection["Members"] = std::string("@@Members@@");
    std::string frame =
        nlohmann::json(std::move(collection))
            .dump(2, ' ', true, nlohmann::json::error_handler_t::replace);
    const size_t at = frame.find(placeholder);

    size_t membersSize = 2;
    std::vector<size_t> pending(texts.blocks.size());
    if (!members.empty())
    {
        membersSize = 6 + 4 + ((members.size() - 1) * 6);
        for (const LogEntryTexts::Entry& member : members)
        {
            membersSize += member.size;
            pending[member.block]++;
        }
    }
    std::string body;
    body.reserve(frame.size() - placeholder.size() + membersSize);
    body.append(frame, 0, at);
    if (members.empty())
    {
        body += "[]";
    }
    else
    {
        body += "[\n    ";
        bool first = true;
        std::pair<std::optional<size_t>, std::string> cache;
        for (const LogEntryTexts::Entry& member : members)
        {
            if (!first)
            {
                body += ",\n    ";
            }
            first = false;
            body += logEntryText(texts, member, cache);
            if (--pending[member.block] == 0)
            {
                std::string().swap(texts.blocks[member.block].data);
            }
        }
        body += "\n  ]";
    }
    body.append(frame, at + placeholder.size());
    return body;
}

inline std::string logEntryCollectionToText(
    nlohmann::json::object_t&& collection, LogEntryTexts& texts)
{
    std::vector<LogEntryTexts::Entry>& members = texts.entries;
    std::ranges::sort(members, [](const LogEntryTexts::Entry& a,
                                  const LogEntryTexts::Entry& b) {
        if (!a.id || !b.id)
        {
            return !a.id && b.id;
        }
        return alphanumComp(*a.id, *b.id) < 0;
    });
    collection["Members@odata.count"] = members.size();
    return collectionToText(std::move(collection), texts);
}

inline void afterLogEntriesGetManagedObjectsAsText(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    nlohmann::json::object_t& collection, const std::string& collectionStr,
    const std::string_view memberId, const std::string& logEntryDescriptor,
    const boost::system::error_code& ec, sdbusplus::message_t& msg)
{
    auto toTree = [&asyncResp, &collection]() {
        for (auto& [key, value] : collection)
        {
            asyncResp->res.jsonValue[key] = std::move(value);
        }
    };
    if (ec)
    {
        toTree();
        afterLogEntriesGetManagedObjects(asyncResp, collectionStr, memberId,
                                         logEntryDescriptor, ec, msg);
        return;
    }
    LogEntryTexts members;
    bool entryOk = true;
    bool parsed = dbus::utility::forEachManagedObject(
        msg, [&](const sdbusplus::object_path& /*path*/,
                 const dbus::utility::DBusInterfacesMap& interfaces) {
            nlohmann::json::array_t entry;
            entryOk = appendLogEntryFromObject(asyncResp, entry, interfaces,
                                               collectionStr, memberId,
                                               logEntryDescriptor);
            if (entryOk && !entry.empty())
            {
                addLogEntryText(members, entry.front());
            }
            return entryOk;
        });
    if (!entryOk)
    {
        toTree();
        return;
    }
    if (!parsed)
    {
        toTree();
        messages::internalError(asyncResp->res);
        return;
    }
    boost::asio::post(getIoContext(), [asyncResp,
                                       collection = std::move(collection),
                                       members = std::move(members)]() mutable {
        asyncResp->res.writeSerializedJson(
            logEntryCollectionToText(std::move(collection), members));
    });
}

inline void dBusEventLogEntryCollection(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    LogServiceParentCollection collection, bool asText = false)
{
    const std::string_view memberId =
        getMemberIdFromParentCollection(collection);
    const std::string collectionStr =
        logServiceParentCollectionToString(collection);
    const std::string logEntryDescriptor =
        getLogEntryDescriptorFromParentCollection(collection);

    if (collectionStr.empty() || memberId.empty() || logEntryDescriptor.empty())
    {
        messages::internalError(asyncResp->res);
        return;
    }

    // Collections don't include the static data added by SubRoute
    // because it has a duplicate entry for members
    nlohmann::json::object_t frame;
    frame["@odata.type"] = "#LogEntryCollection.LogEntryCollection";
    frame["@odata.id"] =
        boost::urls::format("/redfish/v1/{}/{}/LogServices/EventLog/Entries",
                            collectionStr, memberId);
    frame["Name"] = std::format("{} Event Log Entries", logEntryDescriptor);
    frame["Description"] =
        std::format("Collection of {} Event Log Entries", logEntryDescriptor);

    // DBus implementation of EventLog/Entries
    // Make call to Logging Service to find all log entry objects
    sdbusplus::object_path path("/xyz/openbmc_project/logging");
    if (asText)
    {
        dbus::utility::getManagedObjectsMessage(
            "xyz.openbmc_project.Logging", path,
            [asyncResp, frame = std::move(frame), collectionStr, memberId,
             logEntryDescriptor](const boost::system::error_code& ec,
                                 sdbusplus::message_t& msg) mutable {
                afterLogEntriesGetManagedObjectsAsText(
                    asyncResp, frame, collectionStr, memberId,
                    logEntryDescriptor, ec, msg);
            });
        return;
    }
    for (auto& [key, value] : frame)
    {
        asyncResp->res.jsonValue[key] = std::move(value);
    }
    dbus::utility::getManagedObjectsMessage(
        "xyz.openbmc_project.Logging", path,
        [asyncResp, collectionStr, memberId, logEntryDescriptor](
            const boost::system::error_code& ec, sdbusplus::message_t& msg) {
            afterLogEntriesGetManagedObjects(asyncResp, collectionStr, memberId,
                                             logEntryDescriptor, ec, msg);
        });
}

inline void afterDBusEventLogEntryGet(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& collectionStr, const std::string_view memberId,
    const std::string& logEntryDescriptor, const std::string& entryID,
    const boost::system::error_code& ec,
    const dbus::utility::DBusPropertiesMap& resp)
{
    if (ec.value() == EBADR)
    {
        messages::resourceNotFound(asyncResp->res, "EventLogEntry", entryID);
        return;
    }
    if (ec)
    {
        BMCWEB_LOG_ERROR("EventLogEntry (DBus) resp_handler got error {}", ec);
        messages::internalError(asyncResp->res);
        return;
    }

    std::optional<DbusEventLogEntry> optEntry =
        fillDbusEventLogEntryFromPropertyMap(resp);

    if (!optEntry.has_value())
    {
        messages::internalError(asyncResp->res);
        return;
    }

    fillEventLogLogEntryFromDbusLogEntry(
        asyncResp, *optEntry, asyncResp->res.jsonValue, collectionStr, memberId,
        logEntryDescriptor);
}

inline void dBusEventLogEntryGet(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    LogServiceParentCollection collection, std::string entryID)
{
    const std::string collectionStr =
        logServiceParentCollectionToString(collection);
    const std::string_view memberId =
        getMemberIdFromParentCollection(collection);
    const std::string logEntryDescriptor =
        getLogEntryDescriptorFromParentCollection(collection);

    if (collectionStr.empty() || memberId.empty() || logEntryDescriptor.empty())
    {
        messages::internalError(asyncResp->res);
        return;
    }

    dbus::utility::escapePathForDbus(entryID);

    // DBus implementation of EventLog/Entries
    // Make call to Logging Service to find all log entry objects
    dbus::utility::getAllProperties(
        "xyz.openbmc_project.Logging",
        "/xyz/openbmc_project/logging/entry/" + entryID, "",
        std::bind_front(afterDBusEventLogEntryGet, asyncResp, collectionStr,
                        memberId, logEntryDescriptor, entryID));
}

inline void dBusEventLogEntryPatch(
    const crow::Request& req,
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& entryId)
{
    std::optional<bool> resolved;

    if (!json_util::readJsonPatch(req, asyncResp->res, "Resolved", resolved))
    {
        return;
    }
    BMCWEB_LOG_DEBUG("Set Resolved");

    setDbusProperty(asyncResp, "Resolved", "xyz.openbmc_project.Logging",
                    "/xyz/openbmc_project/logging/entry/" + entryId,
                    "xyz.openbmc_project.Logging.Entry", "Resolved",
                    resolved.value_or(false));
}

// Process response from Logging service.
inline void afterDBusEventLogEntryDelete(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& entryID, const boost::system::error_code& ec)
{
    BMCWEB_LOG_DEBUG("EventLogEntry (DBus) doDelete callback: Done");
    if (ec)
    {
        if (ec.value() == EBADR)
        {
            messages::resourceNotFound(asyncResp->res, "LogEntry", entryID);
            return;
        }
        // TODO Handle for specific error code
        BMCWEB_LOG_ERROR(
            "EventLogEntry (DBus) doDelete respHandler got error {}", ec);
        asyncResp->res.result(
            boost::beast::http::status::internal_server_error);
        return;
    }

    messages::success(asyncResp->res);
}

inline void dBusEventLogEntryDelete(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp, std::string entryID)
{
    BMCWEB_LOG_DEBUG("Do delete single event entries.");

    dbus::utility::escapePathForDbus(entryID);

    // Make call to Logging service to request Delete Log
    dbus::utility::async_method_call(
        asyncResp,
        std::function<void(const boost::system::error_code&)>(
            std::bind_front(afterDBusEventLogEntryDelete, asyncResp, entryID)),
        "xyz.openbmc_project.Logging",
        "/xyz/openbmc_project/logging/entry/" + entryID,
        "xyz.openbmc_project.Object.Delete", "Delete");
}

// Process response from Logging service.
inline void afterDBusLogServiceActionsClear(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const boost::system::error_code& ec)
{
    BMCWEB_LOG_DEBUG("doClearLog resp_handler callback: Done");
    if (ec)
    {
        // TODO Handle for specific error code
        BMCWEB_LOG_ERROR("doClearLog resp_handler got error {}", ec);
        asyncResp->res.result(
            boost::beast::http::status::internal_server_error);
        return;
    }

    messages::success(asyncResp->res);
}

inline void dBusLogServiceActionsClear(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp)
{
    BMCWEB_LOG_DEBUG("Do delete all entries.");

    // Make call to Logging service to request Clear Log
    dbus::utility::async_method_call(
        asyncResp,
        std::function<void(const boost::system::error_code&)>(
            std::bind_front(afterDBusLogServiceActionsClear, asyncResp)),
        "xyz.openbmc_project.Logging", "/xyz/openbmc_project/logging",
        "xyz.openbmc_project.Collection.DeleteAll", "DeleteAll");
}

inline void downloadEventLogEntry(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& entryID, const std::string& downloadEntryType)
{
    std::string entryPath =
        sdbusplus::object_path("/xyz/openbmc_project/logging/entry") / entryID;

    auto downloadEventLogEntryHandler =
        [asyncResp, entryID,
         downloadEntryType](const boost::system::error_code& ec,
                            const sdbusplus::message::unix_fd& unixfd) {
            log_services_utils::downloadEntryCallback(
                asyncResp, entryID, downloadEntryType, ec, unixfd);
        };

    dbus::utility::async_method_call(
        asyncResp, std::move(downloadEventLogEntryHandler),
        "xyz.openbmc_project.Logging", entryPath,
        "xyz.openbmc_project.Logging.Entry", "GetEntry");
}
} // namespace eventlog_utils
} // namespace redfish
