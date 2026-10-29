#include "utils/origin_utils.hpp"

#include <string>

#include <gtest/gtest.h>

namespace redfish::origin_utils
{
namespace
{

TEST(ResolveDbusPathToRedfishUri, AcceleratorPortIsProcessorPort)
{
    EXPECT_EQ(resolveDbusPathToRedfishUri(
                  "/xyz/openbmc_project/inventory/system/accelerator/GPU_0/"
                  "Ports/NVLink_16",
                  ""),
              processorPrefix + "GPU_0/Ports/NVLink_16");
}

TEST(ResolveDbusPathToRedfishUri, ProcessorPortUnchanged)
{
    EXPECT_EQ(resolveDbusPathToRedfishUri(
                  "/xyz/openbmc_project/inventory/system/processors/GPU_0/"
                  "Ports/NVLink_16",
                  ""),
              processorPrefix + "GPU_0/Ports/NVLink_16");
}

TEST(ResolveDbusPathToRedfishUri, UnknownPathHasNoUri)
{
    EXPECT_EQ(resolveDbusPathToRedfishUri(
                  "/xyz/openbmc_project/inventory/system/unknown/GPU_0", ""),
              "");
}

} // namespace
} // namespace redfish::origin_utils
