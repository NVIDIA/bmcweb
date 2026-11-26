// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES.
// All rights reserved.
#include "async_resp.hpp"
#include "utils/nvidia_console_utils.hpp"

#include <asm-generic/errno.h>

#include <boost/beast/http/status.hpp>
#include <boost/system/errc.hpp>
#include <boost/system/error_code.hpp>

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include <gtest/gtest.h> // IWYU pragma: keep

// IWYU pragma: no_include <gtest/gtest-message.h>
// IWYU pragma: no_include <gtest/gtest-test-part.h>
// IWYU pragma: no_include "gtest/gtest_pred_impl.h"

namespace redfish::nvidia_console_utils
{
namespace
{

TEST(ExitKeyText, ControlByteIsShownAsCtrlLetter)
{
    constexpr std::array<uint8_t, 2> key{0x0c, 'x'};
    EXPECT_EQ(exitKeyText(key), "Ctrl-L x");

    constexpr std::array<uint8_t, 3> twice{0x0c, 0x0c, 'x'};
    EXPECT_EQ(exitKeyText(twice), "Ctrl-L Ctrl-L x");

    constexpr std::array<uint8_t, 2> escape{0x1b, 0x00};
    EXPECT_EQ(exitKeyText(escape), "Ctrl-[ Ctrl-@");
}

TEST(ExitKeyText, PrintableByteIsShownAsItself)
{
    constexpr std::array<uint8_t, 2> key{'~', '.'};
    EXPECT_EQ(exitKeyText(key), "~ .");
}

TEST(ExitKeyText, OtherByteIsShownAsHex)
{
    constexpr std::array<uint8_t, 3> key{' ', 0x7f, 0xff};
    EXPECT_EQ(exitKeyText(key), "0x20 0x7F 0xFF");
}

TEST(ExitKeyText, EmptyKeyGivesEmptyText)
{
    EXPECT_EQ(exitKeyText(std::span<const uint8_t>{}), "");
}

TEST(AfterGetEscapeSequence, KeyReplacesTheDefaultText)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    nlohmann::json& text =
        asyncResp->res
            .jsonValue["SerialConsole"]["SSH"]["HotKeySequenceDisplay"];
    text = "Press ~. to exit console";

    afterGetEscapeSequence(asyncResp, {}, {0x0c, 'x'});
    EXPECT_EQ(text, "Press Ctrl-L x to exit console");
}

TEST(AfterGetEscapeSequence, EmptyKeyOrAbsentPropertyKeepsTheDefaultText)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    nlohmann::json& text =
        asyncResp->res
            .jsonValue["SerialConsole"]["SSH"]["HotKeySequenceDisplay"];
    text = "Press ~. to exit console";

    afterGetEscapeSequence(asyncResp, {}, {});
    EXPECT_EQ(text, "Press ~. to exit console");

    afterGetEscapeSequence(asyncResp,
                           boost::system::errc::make_error_code(
                               boost::system::errc::host_unreachable),
                           {0x0c, 'x'});
    EXPECT_EQ(text, "Press ~. to exit console");

    afterGetEscapeSequence(
        asyncResp,
        boost::system::error_code(EBADR, boost::system::system_category()),
        {0x0c, 'x'});
    EXPECT_EQ(text, "Press ~. to exit console");
    EXPECT_EQ(asyncResp->res.result(), boost::beast::http::status::ok);
}

TEST(AfterGetEscapeSequence, OtherErrorIsReported)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();

    afterGetEscapeSequence(
        asyncResp,
        boost::system::errc::make_error_code(boost::system::errc::timed_out),
        {0x0c, 'x'});
    EXPECT_EQ(asyncResp->res.result(),
              boost::beast::http::status::internal_server_error);
}

} // namespace
} // namespace redfish::nvidia_console_utils
