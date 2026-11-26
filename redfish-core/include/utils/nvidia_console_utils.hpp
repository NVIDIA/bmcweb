// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES.
// All rights reserved.
#pragma once

#include "bmcweb_config.h"

#include "async_resp.hpp"
#include "dbus_utility.hpp"
#include "error_messages.hpp"
#include "logging.hpp"

#include <asm-generic/errno.h>

#include <boost/asio/error.hpp>
#include <boost/system/error_code.hpp>

#include <cstdint>
#include <format>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace redfish::nvidia_console_utils
{

constexpr uint8_t spaceCharacter = 0x20;
constexpr uint8_t firstPrintable = 0x21;
constexpr uint8_t lastPrintable = 0x7e;
constexpr uint8_t controlToLetter = 0x40;

// The keys of a console exit sequence, e.g. {0x0c, 'x'} gives "Ctrl-L x"
inline std::string exitKeyText(std::span<const uint8_t> key)
{
    std::string text;

    for (uint8_t byte : key)
    {
        if (!text.empty())
        {
            text += ' ';
        }

        if (byte < spaceCharacter)
        {
            text += "Ctrl-";
            text += static_cast<char>(byte + controlToLetter);
        }
        else if (byte >= firstPrintable && byte <= lastPrintable)
        {
            text += static_cast<char>(byte);
        }
        else
        {
            text += std::format("0x{:02X}", byte);
        }
    }

    return text;
}

// A console without the property, or without a custom key, keeps the default
inline void afterGetEscapeSequence(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const boost::system::error_code& ec, const std::vector<uint8_t>& key)
{
    if (ec)
    {
        if (ec.value() != EBADR &&
            ec.value() != boost::asio::error::host_unreachable)
        {
            BMCWEB_LOG_ERROR("D-Bus response error: {}", ec);
            messages::internalError(asyncResp->res);
        }
        return;
    }

    if (key.empty())
    {
        return;
    }

    asyncResp->res.jsonValue["SerialConsole"]["SSH"]["HotKeySequenceDisplay"] =
        "Press " + exitKeyText(key) + " to exit console";
}

// Replaces the default HotKeySequenceDisplay by the key the console reports
inline void getExitKeyDisplay(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp)
{
    if constexpr (BMCWEB_NVIDIA_OEM_BF_PROPERTIES)
    {
        dbus::utility::getProperty<std::vector<uint8_t>>(
            "xyz.openbmc_project.Console.default",
            "/xyz/openbmc_project/console/default", "com.nvidia.Console.Client",
            "EscapeSequence",
            std::bind_front(afterGetEscapeSequence, asyncResp));
    }
}

} // namespace redfish::nvidia_console_utils
