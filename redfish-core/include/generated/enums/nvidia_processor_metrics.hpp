// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright OpenBMC Authors
#pragma once
#include <nlohmann/json.hpp>

namespace nvidia_processor_metrics
{
// clang-format off

enum class PerformanceStateType{
    Invalid,
    Normal,
    Throttled,
    Degraded,
};

enum class EDPViolationStateType{
    Invalid,
    Normal,
    OutOfRange,
};

enum class LPUActivityMonitorState{
    Invalid,
    Idle,
    Isolated,
    Active,
    Halted,
};

enum class PStateType{
    Invalid,
    P0,
    P1,
    P2,
    P3,
    P4,
    P5,
    P6,
    P7,
    P8,
    P9,
    P10,
    P11,
    P12,
    P13,
    P14,
    P15,
};

NLOHMANN_JSON_SERIALIZE_ENUM(PerformanceStateType, {
    {PerformanceStateType::Invalid, "Invalid"},
    {PerformanceStateType::Normal, "Normal"},
    {PerformanceStateType::Throttled, "Throttled"},
    {PerformanceStateType::Degraded, "Degraded"},
});

NLOHMANN_JSON_SERIALIZE_ENUM(EDPViolationStateType, {
    {EDPViolationStateType::Invalid, "Invalid"},
    {EDPViolationStateType::Normal, "Normal"},
    {EDPViolationStateType::OutOfRange, "OutOfRange"},
});

NLOHMANN_JSON_SERIALIZE_ENUM(LPUActivityMonitorState, {
    {LPUActivityMonitorState::Invalid, "Invalid"},
    {LPUActivityMonitorState::Idle, "Idle"},
    {LPUActivityMonitorState::Isolated, "Isolated"},
    {LPUActivityMonitorState::Active, "Active"},
    {LPUActivityMonitorState::Halted, "Halted"},
});

NLOHMANN_JSON_SERIALIZE_ENUM(PStateType, {
    {PStateType::Invalid, "Invalid"},
    {PStateType::P0, "P0"},
    {PStateType::P1, "P1"},
    {PStateType::P2, "P2"},
    {PStateType::P3, "P3"},
    {PStateType::P4, "P4"},
    {PStateType::P5, "P5"},
    {PStateType::P6, "P6"},
    {PStateType::P7, "P7"},
    {PStateType::P8, "P8"},
    {PStateType::P9, "P9"},
    {PStateType::P10, "P10"},
    {PStateType::P11, "P11"},
    {PStateType::P12, "P12"},
    {PStateType::P13, "P13"},
    {PStateType::P14, "P14"},
    {PStateType::P15, "P15"},
});

// clang-format on
} // namespace nvidia_processor_metrics
