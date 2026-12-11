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
#pragma once

#include "component_integrity.hpp"
#include "dbus_utility.hpp"
#include "debug_token/base.hpp"
#include "debug_token/request_utils.hpp"
#include "debug_token/unified/request.hpp"
#include "nvidia_messages.hpp"
#include "task.hpp"
#include "utils/dbus_utils.hpp"

#include <sdbusplus/message/native_types.hpp>

#include <array>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

namespace redfish::debug_token::request
{

using Result = std::string;
using ResultCallback =
    std::function<void(const std::shared_ptr<task::TaskData>&, Result)>;

/**
 * @brief Handler class for managing aggregated SPDM token requests
 *
 * This class handles asynchronous SPDM token requests for debug token
 * operations across multiple SPDM responders. It manages the complete lifecycle
 * of SPDM operations including DBus communication, timeout handling, error
 * processing, and result aggregation.
 *
 * The class aggregates results from multiple SPDM responders and provides
 * a unified callback interface. It uses std::enable_shared_from_this to
 * ensure proper lifetime management during asynchronous operations.
 *
 * The class provides two operation initiation methods:
 * - Discovery: Aggregates results from SPDM responders, filtering by debug
 *   token action objects when any are present
 * - Direct service/object path: Uses provided service and object path
 *   directly for single responder operations
 *
 * @note This class is non-copyable and non-movable due to shared state
 *       management
 * @note All operations are asynchronous and use callbacks for completion
 *       notification
 * @note Results are aggregated into a vector of single operation results
 */
class Handler : public std::enable_shared_from_this<Handler>
{
  public:
    // Delete copy constructor and assignment operator since this class manages
    // shared state and should not be copied
    Handler(const Handler&) = delete;
    Handler& operator=(const Handler&) = delete;

    // Delete move constructor and assignment operator since this class manages
    // shared state and should not be moved
    Handler(Handler&&) = delete;
    Handler& operator=(Handler&&) = delete;
    /**
     * @brief Start an aggregated SPDM debug token request
     *
     * When debug token action objects are present, only matching SPDM
     * responders are queried. When no action objects are found, all discovered
     * SPDM responders are queried.
     *
     * @param tokenRequestType The token type for the SPDM operation
     * @param taskPointer The task data for the operation
     * @param cb The callback function to be called when all operations
     *           complete (successfully or with error)
     *
     * @note The operation is asynchronous and the callback will be invoked
     *       when all operations complete or timeout
     * @note If no SPDM responders are found, the callback will be invoked
     *       with an empty result vector
     */
    static void startOperation(
        const TokenType& tokenRequestType,
        const std::shared_ptr<task::TaskData>& taskPointer, ResultCallback cb)
    {
        struct MakeSharedHelper : public Handler
        {
            MakeSharedHelper(const TokenType& tokenRequestType,
                             const std::shared_ptr<task::TaskData>& taskPointer,
                             ResultCallback cb) :
                Handler(tokenRequestType, taskPointer, std::move(cb))
            {}
        };
        std::shared_ptr<Handler> handler = std::make_shared<MakeSharedHelper>(
            tokenRequestType, taskPointer, std::move(cb));
        handler->run();
    }

    /**
     * @brief Start an aggregated SPDM operation for a specific DBus object
     *        and service
     *
     * This function initiates a SPDM token request operation using a specific
     * DBus service and object path. It creates a shared pointer to a new
     * Handler object and initializes it with the provided token type and
     * callback function. This method bypasses discovery and uses the provided
     * service and object path directly.
     *
     * @param objects The DBus service names and object paths for the SPDM
     * requests
     * @param tokenRequestType The token type for the SPDM operation
     * @param taskPointer The task data for the operation
     * @param cb The callback function to be called when the operation
     *           completes (successfully or with error)
     *
     * @note The operation is asynchronous and the callback will be invoked
     *       when the operation completes or times out
     * @note This method is typically used when the service and object path
     *       are already known, avoiding the overhead of discovery
     */
    static void startOperation(
        const std::vector<std::tuple<std::string, std::string>>& objects,
        const TokenType& tokenRequestType,
        const std::shared_ptr<task::TaskData>& taskPointer, ResultCallback cb)
    {
        struct MakeSharedHelper : public Handler
        {
            MakeSharedHelper(const TokenType& tokenRequestType,
                             const std::shared_ptr<task::TaskData>& taskPointer,
                             ResultCallback cb) :
                Handler(tokenRequestType, taskPointer, std::move(cb))
            {}
        };
        std::shared_ptr<Handler> handler = std::make_shared<MakeSharedHelper>(
            tokenRequestType, taskPointer, std::move(cb));
        handler->run(objects);
    }

    /**
     * @brief Destructor for the SPDM Handler
     *
     * Ensures that any pending callback is invoked with the current result
     * before the handler is destroyed. This guarantees that callers are
     * always notified of the operation outcome, even if the handler is
     * destroyed before explicit completion.
     */
    ~Handler()
    {
        if (enumeratedObjects > 0)
        {
            task->percentComplete =
                static_cast<int>(100 * completedObjects / enumeratedObjects);
        }
        if (requestType == TokenType::DebugTokenRequest && requests.empty())
        {
            task->messages.emplace_back(
                messages::resourceErrorsDetectedFormatError(
                    "Debug token request acquisition",
                    "No valid debug token request responses"));
            task->state = "Exception";
            task->messages.emplace_back(
                messages::taskCompletedWarning(std::to_string(task->index)));
        }
        else if (completedObjects == 0)
        {
            task->messages.emplace_back(
                messages::resourceErrorsDetectedFormatError(
                    "Debug token request acquisition",
                    "No valid debug token request responses"));
            task->state = "Stopping";
            task->messages.emplace_back(
                messages::taskAborted(std::to_string(task->index)));
        }
        else if (completedObjects == enumeratedObjects)
        {
            task->state = "Completed";
            task->messages.emplace_back(
                messages::taskCompletedOK(std::to_string(task->index)));
        }
        else
        {
            task->state = "Exception";
            task->messages.emplace_back(
                messages::taskCompletedWarning(std::to_string(task->index)));
        }
        if (!requests.empty())
        {
            auto file = generateTokenRequestFile(requests);
            result = std::string(file.begin(), file.end());
        }
        if (callback)
        {
            callback(task, result);
        }
    }

  private:
    /**
     * @brief Private constructor for the SPDM Handler
     *
     * Constructs a new Handler instance with the specified token type and
     * callback function. This constructor is private to enforce the use of
     * the static startOperation methods for creating handler instances.
     *
     * @param tokenRequestType The token type for the SPDM operation
     * @param taskPointer The task data for the operation
     * @param cb The callback function to be called when all operations
     *           complete (successfully or with error)
     */
    Handler(const TokenType& tokenRequestType,
            const std::shared_ptr<task::TaskData>& taskPointer,
            ResultCallback cb) :
        requestType(tokenRequestType), task(taskPointer),
        callback(std::move(cb))
    {}

    TokenType requestType;
    const std::shared_ptr<task::TaskData> task;
    size_t enumeratedObjects{0};
    size_t completedObjects{0};
    Result result;
    ResultCallback callback;
    std::vector<std::vector<uint8_t>> requests;

    /**
     * @brief Discover SPDM responders for token requests
     *
     * This function initiates the SPDM operation by discovering all available
     * SPDM responder interfaces in the system. It performs a subtree query
     * to find all SPDM responder services and object paths.
     *
     * @note This is an internal method called by the public startOperation
     *       methods
     * @note If no SPDM responders are found, the operation will be terminated
     *       with an error
     */
    void run()
    {
        constexpr std::array<std::string_view, 1> interfaces = {
            spdmResponderIntf};
        dbus::utility::getSubTree(std::string(rootSPDMDbusPath), 0, interfaces,
                                  std::bind_front(&Handler::subTreeHandler,
                                                  this, shared_from_this()));
    }

    /**
     * @brief Handle the sub-tree response for SPDM responder discovery
     *
     * This function processes the response from the DBus subtree query used
     * to discover SPDM responder interfaces. It extracts all available
     * services and object paths from the response and initiates operations
     * for each discovered responder.
     *
     * @param self The shared pointer to this handler instance (unused)
     * @param ec Error code from the DBus subtree query
     * @param resp The subtree response containing available services and
     *             object paths
     *
     * @note If no SPDM responders are found or an error occurs, the operation
     *       is terminated with an appropriate error message
     * @note Responders are filtered when debug token action objects exist
     */
    void subTreeHandler(const std::shared_ptr<Handler>& /*unused*/,
                        const boost::system::error_code& ec,
                        const dbus::utility::MapperGetSubTreeResponse& resp)
    {
        if (ec)
        {
            BMCWEB_LOG_ERROR("Failed to enumerate SPDM responders: {}", ec);
            return;
        }
        if (resp.empty())
        {
            BMCWEB_LOG_ERROR("DebugToken SPDM error: "
                             "no objects with SPDM responder interface found");
            return;
        }
        std::vector<std::tuple<std::string, std::string>> objects;
        objects.reserve(resp.size());
        for (const auto& [path, serviceMap] : resp)
        {
            // Keep aggregate debug-token requests scoped to spdmd.
            for (const auto& [service, interfaces] : serviceMap)
            {
                if (service == spdmBusName)
                {
                    objects.emplace_back(service, path);
                    break;
                }
            }
        }
        constexpr std::array<std::string_view, 1> interfaces = {
            debugTokenActionIntf};
        dbus::utility::getSubTreeReportNotFound(
            std::string(debugTokenBasePath), 0, interfaces,
            std::bind_front(&Handler::filterDebugTokenResponders,
                            shared_from_this(), std::move(objects)));
    }

    /**
     * @brief Start aggregate requests for eligible SPDM responders
     *
     * Match the last component of each SPDM responder path against the object
     * names returned for DebugToken.Action. Report unmatched responders as
     * unsupported. If ObjectMapper reports ResourceNotFound or returns an
     * empty subtree, query all discovered responders. Other lookup errors
     * stop the request.
     *
     * @param objects Service and object path pairs for discovered responders
     * @param ec Error code from the DebugToken.Action subtree lookup
     * @param subtree Objects exposing DebugToken.Action
     */
    void filterDebugTokenResponders(
        const std::vector<std::tuple<std::string, std::string>>& objects,
        const boost::system::error_code& ec,
        const dbus::utility::MapperGetSubTreeResponse& subtree)
    {
        if (ec && !isObjectMapperNotFound(ec))
        {
            BMCWEB_LOG_ERROR("Failed to enumerate debug token objects: {}", ec);
            return;
        }
        // Platforms without debug token action objects use all responders.
        if (ec || subtree.empty())
        {
            run(objects);
            return;
        }

        // Filter out SPDM responders that do not have corresponding
        // DebugToken.Action objects
        std::unordered_set<std::string> debugTokenObjectNames;
        for (const auto& [path, services] : subtree)
        {
            debugTokenObjectNames.insert(
                sdbusplus::object_path(path).filename());
        }
        std::vector<std::tuple<std::string, std::string>> supportedResponders;
        supportedResponders.reserve(objects.size());
        for (const auto& [service, path] : objects)
        {
            const std::string spdmResponderName =
                sdbusplus::object_path(path).filename();
            if (!debugTokenObjectNames.contains(spdmResponderName))
            {
                task->messages.emplace_back(
                    messages::debugTokenUnsupported(spdmResponderName));
                continue;
            }
            supportedResponders.emplace_back(service, path);
        }
        run(supportedResponders);
    }

    /**
     * @brief Run SPDM operations for specified responders
     *
     * This function initiates SPDM token requests for specified SPDM responder
     * services. It creates individual operations for each responder and sets up
     * result aggregation.
     *
     * @param objects Vector of service and object path pairs for SPDM
     * responders
     *
     * @note This method sets up asynchronous operations for each specified
     *       responder
     * @note Results are aggregated and passed to the callback when all
     *       operations complete
     */
    void run(const std::vector<std::tuple<std::string, std::string>>& objects)
    {
        enumeratedObjects = objects.size();
        requests.reserve(objects.size());
        for (const auto& [service, objectPath] : objects)
        {
            unified::spdm_request::Handler::startOperation(
                service, objectPath, requestType,
                std::bind_front(&Handler::resultHandler, this,
                                shared_from_this(), objectPath));
        }
    }

    /**
     * @brief Handle the aggregated result of SPDM operations
     *
     * This function processes the aggregated results from all SPDM operations,
     * updates the task status and messages, generates the final token request
     * file, and sets the result. It handles both successful responses and
     * error cases, updating the task completion percentage and state
     * accordingly.
     *
     * @param self The shared self pointer to the parent object (unused)
     * @param spdmResult The aggregated results from all SPDM operations
     */
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    void resultHandler(const std::shared_ptr<Handler>& /*unused*/,
                       const std::string& objectPath,
                       const unified::spdm_request::Result& singleOpResult)
    {
        std::string objectName =
            std::filesystem::path(objectPath).filename().string();
        if (std::holds_alternative<std::vector<uint8_t>>(singleOpResult))
        {
            // TLV structure already contains its own header, no need for
            // additional header
            requests.emplace_back(
                std::get<std::vector<uint8_t>>(singleOpResult));
            task->messages.emplace_back(
                messages::debugTokenRequestSuccess(objectName));
            ++completedObjects;
            task->percentComplete =
                static_cast<int>(100 * completedObjects / enumeratedObjects);
        }
        else
        {
            std::string error = std::get<std::string>(singleOpResult);
            if (error == "Error_RequesterCommunication")
            {
                ++completedObjects;
                task->messages.emplace_back(
                    messages::debugTokenUnsupported(objectName));
            }
            else
            {
                task->messages.emplace_back(
                    messages::resourceErrorsDetectedFormatError(
                        objectName, "SPDM error: " + error));
            }
        }
    }
};

} // namespace redfish::debug_token::request
