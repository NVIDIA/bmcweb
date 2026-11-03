// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION &
// AFFILIATES. All rights reserved.

#include "utils/fw_utils.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <limits>

#include <gtest/gtest.h>

namespace redfish::fw_util
{
namespace
{

// The slot handlers read the value from D-Bus, so the conversion they share is
// tested directly.
TEST(FirmwareComparisonNumberToJson, ZeroIsNullOtherValuesAreReported)
{
    EXPECT_EQ(firmwareComparisonNumberToJson(0), nullptr);
    EXPECT_EQ(firmwareComparisonNumberToJson(1), 1);
    EXPECT_EQ(
        firmwareComparisonNumberToJson(std::numeric_limits<uint32_t>::max()),
        std::numeric_limits<uint32_t>::max());
}

} // namespace
} // namespace redfish::fw_util
