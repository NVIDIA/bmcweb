/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION &
 * AFFILIATES. All rights reserved.
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <charconv>
#include <cstdint>
#include <optional>
#include <string_view>

namespace redfish::nvidia_lpu_thermal_metrics_utils
{

inline constexpr std::string_view lpuModulePrefix = "HGX_LPU_Module_";
inline constexpr std::string_view lpuSensorPrefix = "HGX_LPU_";
inline constexpr uint64_t lpuModuleCount = 8;

inline std::optional<uint64_t> parseIndex(std::string_view value,
                                          std::string_view prefix)
{
    if (!value.starts_with(prefix) || value.size() == prefix.size())
    {
        return std::nullopt;
    }

    value.remove_prefix(prefix.size());
    uint64_t index = 0;
    const std::from_chars_result result =
        std::from_chars(value.begin(), value.end(), index);
    if (result.ec != std::errc{} || result.ptr != value.end())
    {
        return std::nullopt;
    }
    return index;
}

inline std::optional<uint64_t> getLpuModuleIndex(std::string_view chassisId)
{
    const std::optional<uint64_t> module =
        parseIndex(chassisId, lpuModulePrefix);
    if (!module || *module >= lpuModuleCount)
    {
        return std::nullopt;
    }
    return module;
}

inline bool isLpuModuleChassis(std::string_view chassisId)
{
    return getLpuModuleIndex(chassisId).has_value();
}

inline std::optional<uint64_t> getDieLpuIndex(std::string_view sensorName)
{
    if (!sensorName.starts_with(lpuSensorPrefix))
    {
        return std::nullopt;
    }

    constexpr std::string_view dieMarker = "_Die_";
    const std::size_t die = sensorName.find(dieMarker, lpuSensorPrefix.size());
    if (die == std::string_view::npos)
    {
        return std::nullopt;
    }
    return parseIndex(sensorName.substr(0, die), lpuSensorPrefix);
}

inline bool shouldIncludeSensor(std::string_view chassisId,
                                std::string_view metricsType,
                                std::string_view sensorName)
{
    if (metricsType != "thermal")
    {
        return true;
    }

    const std::optional<uint64_t> module = getLpuModuleIndex(chassisId);
    const std::optional<uint64_t> dieLpu = getDieLpuIndex(sensorName);
    if (!module || !dieLpu)
    {
        return true;
    }
    // Each module contains two accelerators. The mockup intentionally lists
    // die temperatures from the first accelerator and VR temperatures from
    // both accelerators.
    return *dieLpu == (*module * 2U);
}

inline bool shouldIncludeChildChassis(std::string_view chassisId,
                                      std::string_view metricsType)
{
    return metricsType != "thermal" || !isLpuModuleChassis(chassisId);
}

inline std::optional<std::string_view> getPhysicalContext(
    std::string_view chassisId, std::string_view sensorName)
{
    if (!isLpuModuleChassis(chassisId))
    {
        return std::nullopt;
    }
    if (getDieLpuIndex(sensorName))
    {
        return "Accelerator";
    }
    if (sensorName.starts_with(lpuSensorPrefix) &&
        sensorName.find("_VDD") != std::string_view::npos &&
        sensorName.find("_Temp_") != std::string_view::npos)
    {
        return "VoltageRegulator";
    }
    if (sensorName.starts_with(lpuModulePrefix) &&
        sensorName.find("_Board_Temp_") != std::string_view::npos)
    {
        return "Board";
    }
    // Module hot-swap controller temperatures; Entity Manager configures the
    // controllers with PhysicalContext VoltageRegulator.
    if (sensorName.starts_with(lpuModulePrefix) &&
        sensorName.find("_HSC_") != std::string_view::npos &&
        sensorName.find("_Temp_") != std::string_view::npos)
    {
        return "VoltageRegulator";
    }
    return std::nullopt;
}

} // namespace redfish::nvidia_lpu_thermal_metrics_utils
