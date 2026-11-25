// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "dbus_utility.hpp"
#include "io_context_singleton.hpp"
#include "logging.hpp"

#include <systemd/sd-bus.h>

#include <boost/asio/post.hpp>
#include <boost/system/error_code.hpp>
#include <sdbusplus/message.hpp>
#include <sdbusplus/message/native_types.hpp>

#include <exception>
#include <string>
#include <utility>

namespace dbus::utility
{

// Calls f(path, interfaces) for each object of an a{oa{sa{sv}}} reply,
// decoding one object at a time. f returns false to stop. Returns false if
// the reply can't be parsed.
template <typename Interfaces = DBusInterfacesMap, typename Func>
bool forEachManagedObject(sdbusplus::message_t& msg, Func&& f)
{
    sd_bus_message* m = msg.get();
    if (sd_bus_message_enter_container(m, SD_BUS_TYPE_ARRAY, "{oa{sa{sv}}}") <=
        0)
    {
        BMCWEB_LOG_ERROR("Managed objects reply: unexpected type");
        return false;
    }
    try
    {
        int r = 0;
        while ((r = sd_bus_message_enter_container(m, SD_BUS_TYPE_DICT_ENTRY,
                                                   "oa{sa{sv}}")) > 0)
        {
            sdbusplus::object_path path;
            Interfaces interfaces;
            msg.read(path, interfaces);
            sd_bus_message_exit_container(m);
            if (!f(path, interfaces))
            {
                return true;
            }
        }
        if (r < 0)
        {
            BMCWEB_LOG_ERROR("Managed objects reply: bad entry: {}", r);
            return false;
        }
        sd_bus_message_exit_container(m);
    }
    catch (const std::exception& e)
    {
        BMCWEB_LOG_ERROR("Managed objects reply parse error: {}", e.what());
        return false;
    }
    return true;
}

// Releases the handler (and its response) after sd-bus frees the reply
template <typename Callback>
inline auto releaseAfterReply(Callback&& callback)
{
    return [cb = std::forward<Callback>(callback)](
               const boost::system::error_code& ec,
               sdbusplus::message_t& msg) mutable {
        cb(ec, msg);
        boost::asio::post(getIoContext(), [held = std::move(cb)]() {});
    };
}

template <typename Callback>
inline void getManagedObjectsMessage(const std::string& service,
                                     const sdbusplus::object_path& path,
                                     Callback&& callback)
{
    async_method_call(releaseAfterReply(std::forward<Callback>(callback)),
                      service, path.str, "org.freedesktop.DBus.ObjectManager",
                      "GetManagedObjects");
}

template <typename Callback>
inline void getAllNameSpaceObjectsMessage(
    const std::string& service, const sdbusplus::object_path& path,
    const std::string& interface, const std::string& nameSpace,
    const std::string& filter, Callback&& callback)
{
    async_method_call(releaseAfterReply(std::forward<Callback>(callback)),
                      service, path.str, interface, "GetAll", nameSpace,
                      filter);
}

} // namespace dbus::utility
