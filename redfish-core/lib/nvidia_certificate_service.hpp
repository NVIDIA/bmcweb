// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright NVIDIA Authors
#pragma once

#include "async_resp.hpp"
#include "error_messages.hpp"
#include "nvidia_error_messages.hpp"

#include <memory>
#include <string>
#include <string_view>

namespace redfish::nvidia
{

inline bool handleNvidiaCertError(
    const std::string_view dbusErrorName, const std::string& certificate,
    const std::string& reason,
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp)
{
    if (dbusErrorName ==
        "xyz.openbmc_project.Certs.Error.CertificateAlreadyExists")
    {
        messages::resourceAlreadyExists(asyncResp->res, "Certificate",
                                        "CertificateString", certificate);
        return true;
    }
    if (dbusErrorName ==
        "xyz.openbmc_project.Certs.Error.CertificateLimitReached")
    {
        messages::createLimitReachedForResource(asyncResp->res);
        return true;
    }
    if (dbusErrorName == "xyz.openbmc_project.Common.Error.NotAllowed")
    {
        messages::resourceErrorsDetectedFormatError(asyncResp->res,
                                                    "Certificate", reason);
        return true;
    }
    return false;
}

} // namespace redfish::nvidia
