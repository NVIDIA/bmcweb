// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright OpenBMC Authors
#pragma once
#include <nlohmann/json.hpp>

namespace nvidia_nst
{
// clang-format off

enum class KnobType{
    Invalid,
    CPUPower,
    GPUPower,
};

NLOHMANN_JSON_SERIALIZE_ENUM(KnobType, {
    {KnobType::Invalid, "Invalid"},
    {KnobType::CPUPower, "CPUPower"},
    {KnobType::GPUPower, "GPUPower"},
});

// clang-format on
} // namespace nvidia_nst
