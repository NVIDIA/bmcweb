/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION &
 * AFFILIATES. All rights reserved.
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include "bmcweb_config.h"

#include <string_view>

namespace redfish::nvidia_power_subsystem_utils
{

/**
 * LP30 baseboard chassis whose Redfish mockup contract omits
 * PowerSubsystem (nvbug 6598107): the baseboard has no power supplies,
 * so the resource is not modeled. Only the vHMC serves HGX_Chassis_0
 * locally; on the BMC the HGX_* tree is aggregated from the vHMC.
 * Gated on the hide-baseboard-power-subsystem option (default
 * disabled) because other platforms consume this branch through the
 * common recipe and do model PowerSubsystem on their HGX_Chassis_0.
 */
inline bool hidePowerSubsystem(std::string_view chassisId)
{
    if constexpr (!BMCWEB_HIDE_BASEBOARD_POWER_SUBSYSTEM)
    {
        return false;
    }
    return chassisId == "HGX_Chassis_0";
}

} // namespace redfish::nvidia_power_subsystem_utils
