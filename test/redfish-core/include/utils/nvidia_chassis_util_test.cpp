// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION &
// AFFILIATES. All rights reserved.

#include "bmcweb_config.h"

#include "async_resp.hpp"
#include "dbus_utility.hpp"
#include "http_response.hpp"
#include "utils/nvidia_chassis_util.hpp"

#include <asm-generic/errno.h>
#include <tinyxml2.h>

#include <boost/beast/http/status.hpp>
#include <boost/system/errc.hpp>
#include <boost/system/error_code.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <initializer_list>
#include <limits>
#include <map>
#include <memory>
#include <numeric>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

namespace redfish::nvidia_chassis_utils
{
namespace
{

void insertAssemblyAndRenumber(
    nlohmann::json& assemblies, std::vector<AssemblySortKey>& keys,
    const std::string& id, const std::string& objPath)
{
    nlohmann::json assembly = {{"PayloadPath", objPath}, {"MemberId", id}};
    insertSortedById(assemblies, keys, id, objPath, assembly);
    for (std::size_t index = 0; index < assemblies.size(); ++index)
    {
        assemblies[index]["MemberId"] = std::to_string(index);
    }
}

TEST(AssemblySortById, ReversedRepliesStayOrderedAfterRenumbering)
{
    nlohmann::json assemblies = nlohmann::json::array();
    std::vector<AssemblySortKey> keys;
    insertAssemblyAndRenumber(assemblies, keys, "2", "/Assembly2");
    insertAssemblyAndRenumber(assemblies, keys, "1", "/Assembly1");
    insertAssemblyAndRenumber(assemblies, keys, "0", "/Assembly0");

    ASSERT_EQ(assemblies.size(), 3);
    EXPECT_EQ(assemblies[0]["PayloadPath"], "/Assembly0");
    EXPECT_EQ(assemblies[1]["PayloadPath"], "/Assembly1");
    EXPECT_EQ(assemblies[2]["PayloadPath"], "/Assembly2");
    EXPECT_EQ(assemblies[0]["MemberId"], "0");
    EXPECT_EQ(assemblies[1]["MemberId"], "1");
    EXPECT_EQ(assemblies[2]["MemberId"], "2");
}

TEST(AssemblySortById, NumericKeysSortPayloadsRatherThanMemberIds)
{
    nlohmann::json assemblies = nlohmann::json::array();
    std::vector<AssemblySortKey> keys;
    insertAssemblyAndRenumber(assemblies, keys, "7", "/Assembly7");
    insertAssemblyAndRenumber(assemblies, keys, "2", "/Assembly2");
    insertAssemblyAndRenumber(assemblies, keys, "10", "/Assembly10");

    ASSERT_EQ(assemblies.size(), 3);
    EXPECT_EQ(assemblies[0]["PayloadPath"], "/Assembly2");
    EXPECT_EQ(assemblies[1]["PayloadPath"], "/Assembly7");
    EXPECT_EQ(assemblies[2]["PayloadPath"], "/Assembly10");
}

TEST(AssemblySortById, InvalidIdsSortLastByObjectPath)
{
    nlohmann::json assemblies = nlohmann::json::array();
    std::vector<AssemblySortKey> keys;
    insertAssemblyAndRenumber(assemblies, keys, "", "/path/z");
    insertAssemblyAndRenumber(assemblies, keys, "junk", "/path/a");
    insertAssemblyAndRenumber(assemblies, keys, "12x", "/path/m");
    insertAssemblyAndRenumber(assemblies, keys, "3", "/path/n");

    ASSERT_EQ(assemblies.size(), 4);
    EXPECT_EQ(assemblies[0]["PayloadPath"], "/path/n");
    EXPECT_EQ(assemblies[1]["PayloadPath"], "/path/a");
    EXPECT_EQ(assemblies[2]["PayloadPath"], "/path/m");
    EXPECT_EQ(assemblies[3]["PayloadPath"], "/path/z");
}

TEST(AssemblySortById, RepeatedIdsUseObjectPathToBreakTies)
{
    nlohmann::json assemblies = nlohmann::json::array();
    std::vector<AssemblySortKey> keys;
    insertAssemblyAndRenumber(assemblies, keys, "0", "/path/Product0");
    insertAssemblyAndRenumber(assemblies, keys, "0", "/path/Board0");

    ASSERT_EQ(assemblies.size(), 2);
    EXPECT_EQ(assemblies[0]["PayloadPath"], "/path/Board0");
    EXPECT_EQ(assemblies[1]["PayloadPath"], "/path/Product0");
}

TEST(EmbeddedProcessorOSState, UnspecifiedOmitsProperty)
{
    auto response = std::make_shared<bmcweb::AsyncResp>();
    afterGetEmbeddedProcessorOSState(
        response, "/state/arm", {},
        "xyz.openbmc_project.State.Boot.Progress.ProgressStages.Unspecified");
    EXPECT_FALSE(response->res.jsonValue.contains(
        nlohmann::json::json_pointer("/Oem/Nvidia/EmbeddedProcessorOSState")));
    EXPECT_EQ(response->res.result(), boost::beast::http::status::ok);
}

TEST(EmbeddedProcessorOSState, ValidResetAndRunningRemainStates)
{
    for (const std::string state : {"ResetBootROM", "OSRunning"})
    {
        auto response = std::make_shared<bmcweb::AsyncResp>();
        afterGetEmbeddedProcessorOSState(
            response, "/state/arm", {},
            "xyz.openbmc_project.State.Boot.Progress.ProgressStages." + state);
        EXPECT_EQ(response->res
                      .jsonValue["Oem"]["Nvidia"]["EmbeddedProcessorOSState"],
                  state);
        EXPECT_EQ(response->res.result(), boost::beast::http::status::ok);
    }
}

TEST(EmbeddedProcessorOSState, PropertyReadErrorRemainsInternalError)
{
    auto response = std::make_shared<bmcweb::AsyncResp>();
    afterGetEmbeddedProcessorOSState(
        response, "/state/arm",
        boost::system::errc::make_error_code(boost::system::errc::io_error),
        "xyz.openbmc_project.State.Boot.Progress.ProgressStages.Unspecified");
    EXPECT_EQ(response->res.result(),
              boost::beast::http::status::internal_server_error);
}

TEST(EmbeddedProcessorOSState, UnrecognizedStateRemainsInternalError)
{
    auto response = std::make_shared<bmcweb::AsyncResp>();
    afterGetEmbeddedProcessorOSState(
        response, "/state/arm", {},
        "xyz.openbmc_project.State.Boot.Progress.ProgressStages.UnknownValue");
    EXPECT_EQ(response->res.result(),
              boost::beast::http::status::internal_server_error);
}

constexpr const char* hostNetworkAccessPath =
    "/xyz/openbmc_project/control/host0/HostManagementNetworkAccess";

TEST(LeakDetectorBelongsToChassis, RequiresExactPathComponent)
{
    constexpr std::string_view endpoint =
        "/xyz/openbmc_project/inventory/system/chassis/Chassis_0";

    EXPECT_TRUE(
        leakDetectorBelongsToChassis(std::string(endpoint), "Chassis_0"));
    EXPECT_FALSE(leakDetectorBelongsToChassis(std::string(endpoint), "0"));
    EXPECT_FALSE(
        leakDetectorBelongsToChassis(std::string(endpoint), "assis_0"));
}

// Walk with find()/contains() rather than operator[]: on a const json a
// missing key is undefined behavior, and absence is what these tests assert.
bool hasHostNetworkAccess(const bmcweb::AsyncResp& asyncResp)
{
    const nlohmann::json& json = asyncResp.res.jsonValue;
    const auto oem = json.find("Oem");
    if (oem == json.end())
    {
        return false;
    }
    const auto nvidia = oem->find("Nvidia");
    if (nvidia == oem->end())
    {
        return false;
    }
    return nvidia->contains("HostManagementNetworkAccess");
}

// A chassis that carries no host_management_network_access association does
// not own the host-NIC control, so the property is omitted -- and that is a
// normal outcome, not a client-visible failure.

TEST(HostManagementNetworkAccess, GetWithoutAssociationOmitsProperty)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();

    afterGetHostNetworkAccessEndpoints(asyncResp, boost::system::error_code{},
                                       dbus::utility::MapperEndPoints{});

    EXPECT_FALSE(hasHostNetworkAccess(*asyncResp));
    EXPECT_EQ(asyncResp->res.result(), boost::beast::http::status::ok);
}

TEST(HostManagementNetworkAccess, GetWithMapperErrorOmitsProperty)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();

    afterGetHostNetworkAccessEndpoints(
        asyncResp,
        boost::system::errc::make_error_code(boost::system::errc::io_error),
        dbus::utility::MapperEndPoints{hostNetworkAccessPath});

    EXPECT_FALSE(hasHostNetworkAccess(*asyncResp));
    EXPECT_EQ(asyncResp->res.result(), boost::beast::http::status::ok);
}

// A write is different: reporting success for a property the BMC never set
// would lie to the client, so the same missing association must fail.

TEST(HostManagementNetworkAccess, PatchWithoutAssociationIsPropertyUnknown)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();

    afterSetHostNetworkAccessEndpoints(asyncResp, true,
                                       boost::system::error_code{},
                                       dbus::utility::MapperEndPoints{});

    EXPECT_EQ(asyncResp->res.result(), boost::beast::http::status::bad_request);
}

TEST(HostManagementNetworkAccess, PatchWithMapperErrorIsPropertyUnknown)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();

    afterSetHostNetworkAccessEndpoints(
        asyncResp, false,
        boost::system::errc::make_error_code(boost::system::errc::io_error),
        dbus::utility::MapperEndPoints{hostNetworkAccessPath});

    EXPECT_EQ(asyncResp->res.result(), boost::beast::http::status::bad_request);
}

// A chassis can have switches in more than one fabric, and the same switch id
// can be used in several of them, so each switch is linked by the fabric of its
// own path.

constexpr const char* fabricsPath =
    "/xyz/openbmc_project/inventory/system/fabrics";

constexpr const char* testChassisPath =
    "/xyz/openbmc_project/inventory/system/chassis/HGX_ConnectX_1";

std::string fabricSwitchPath(std::string_view fabricId,
                             std::string_view switchId)
{
    return std::string(fabricsPath)
        .append("/")
        .append(fabricId)
        .append("/Switches/")
        .append(switchId);
}

nlohmann::json switchLinks(std::initializer_list<std::string_view> uris)
{
    nlohmann::json links = nlohmann::json::array();
    for (std::string_view uri : uris)
    {
        links.push_back({{"@odata.id", std::string(uri)}});
    }
    return links;
}

TEST(FabricSwitchUri, BuildsUriFromFabricAndSwitchOfPath)
{
    EXPECT_EQ(getFabricSwitchUri(
                  fabricSwitchPath("HGX_PCIeTopology_0", "ConnectX_Switch_0")),
              "/redfish/v1/Fabrics/HGX_PCIeTopology_0/Switches/"
              "ConnectX_Switch_0");
}

TEST(FabricSwitchUri, SameSwitchIdInTwoFabricsGivesTwoUris)
{
    EXPECT_EQ(getFabricSwitchUri(
                  fabricSwitchPath("HGX_PCIeTopology_1", "ConnectX_Switch_1")),
              "/redfish/v1/Fabrics/HGX_PCIeTopology_1/Switches/"
              "ConnectX_Switch_1");
    EXPECT_EQ(getFabricSwitchUri(
                  fabricSwitchPath("HGX_PCIeTopology_8", "ConnectX_Switch_1")),
              "/redfish/v1/Fabrics/HGX_PCIeTopology_8/Switches/"
              "ConnectX_Switch_1");
}

TEST(FabricSwitchUri, PathOfNoFabricSwitchGivesNoUri)
{
    const std::vector<std::string> paths = {
        "",
        "/",
        "ConnectX_Switch_1",
        "/ConnectX_Switch_1",
        "/Switches/ConnectX_Switch_1",
        // The switch is not below a Switches level.
        std::string(fabricsPath)
            .append("/HGX_PCIeTopology_1/ConnectX_Switch_1"),
        "/xyz/openbmc_project/inventory/system/chassis/HGX_ConnectX_1/Switch_0",
        // No switch id.
        std::string(fabricsPath).append("/HGX_PCIeTopology_1/Switches/"),
        std::string(fabricsPath).append("/HGX_PCIeTopology_1/Switches"),
        // Not below a fabric: a Switches level of another kind of object.
        std::string(
            "/xyz/openbmc_project/inventory/system/chassis/HGX_ConnectX_1")
            .append("/Switches/Switch_0"),
        // A fabrics level below a root other than the fabric inventory.
        "/other/fabrics/HGX_PCIeTopology_1/Switches/ConnectX_Switch_1",
        std::string("/xyz/openbmc_project/inventory/fabrics")
            .append("/HGX_PCIeTopology_1/Switches/ConnectX_Switch_1"),
        // No fabric id: the Switches level is directly below fabrics.
        std::string(fabricsPath).append("/Switches/ConnectX_Switch_1"),
    };
    for (const std::string& path : paths)
    {
        EXPECT_FALSE(getFabricSwitchUri(path).has_value()) << path;
    }
}

TEST(ChassisFabricSwitches, SingleFabricLinksItsSwitch)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();

    afterGetChassisFabricSwitches(
        asyncResp, testChassisPath, boost::system::error_code{},
        dbus::utility::MapperEndPoints{
            fabricSwitchPath("HGX_PCIeTopology_0", "ConnectX_Switch_0")});

    EXPECT_EQ(asyncResp->res.jsonValue["Links"]["Switches"],
              switchLinks({"/redfish/v1/Fabrics/HGX_PCIeTopology_0/Switches/"
                           "ConnectX_Switch_0"}));
    EXPECT_EQ(asyncResp->res.result(), boost::beast::http::status::ok);
}

TEST(ChassisFabricSwitches, SwitchesOfOneFabricAreSorted)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();

    afterGetChassisFabricSwitches(
        asyncResp, testChassisPath, boost::system::error_code{},
        dbus::utility::MapperEndPoints{
            fabricSwitchPath("HGX_NVLinkFabric_0", "NVSwitch_1"),
            fabricSwitchPath("HGX_NVLinkFabric_0", "NVSwitch_0")});

    EXPECT_EQ(asyncResp->res.jsonValue["Links"]["Switches"],
              switchLinks({"/redfish/v1/Fabrics/HGX_NVLinkFabric_0/Switches/"
                           "NVSwitch_0",
                           "/redfish/v1/Fabrics/HGX_NVLinkFabric_0/Switches/"
                           "NVSwitch_1"}));
}

// A chassis with a switch in its own PCIe topology and one in an extra
// topology, listed by the mapper in no particular order.
TEST(ChassisFabricSwitches, SwitchesOfTwoFabricsAreAllLinked)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();

    afterGetChassisFabricSwitches(
        asyncResp, testChassisPath, boost::system::error_code{},
        dbus::utility::MapperEndPoints{
            fabricSwitchPath("HGX_PCIeTopology_8", "ConnectX_Switch_1"),
            fabricSwitchPath("HGX_PCIeTopology_1", "ConnectX_Switch_1")});

    EXPECT_EQ(asyncResp->res.jsonValue["Links"]["Switches"],
              switchLinks({"/redfish/v1/Fabrics/HGX_PCIeTopology_1/Switches/"
                           "ConnectX_Switch_1",
                           "/redfish/v1/Fabrics/HGX_PCIeTopology_8/Switches/"
                           "ConnectX_Switch_1"}));
    EXPECT_EQ(asyncResp->res.result(), boost::beast::http::status::ok);

    auto otherAsyncResp = std::make_shared<bmcweb::AsyncResp>();

    afterGetChassisFabricSwitches(
        otherAsyncResp, testChassisPath, boost::system::error_code{},
        dbus::utility::MapperEndPoints{
            fabricSwitchPath("HGX_PCIeTopology_9", "ConnectX_Switch_7"),
            fabricSwitchPath("HGX_PCIeTopology_7", "ConnectX_Switch_7")});

    EXPECT_EQ(otherAsyncResp->res.jsonValue["Links"]["Switches"],
              switchLinks({"/redfish/v1/Fabrics/HGX_PCIeTopology_7/Switches/"
                           "ConnectX_Switch_7",
                           "/redfish/v1/Fabrics/HGX_PCIeTopology_9/Switches/"
                           "ConnectX_Switch_7"}));
    EXPECT_EQ(otherAsyncResp->res.result(), boost::beast::http::status::ok);
}

TEST(ChassisFabricSwitches, SameSwitchIdInTwoFabricsKeepsBothLinks)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();

    afterGetChassisFabricSwitches(
        asyncResp, testChassisPath, boost::system::error_code{},
        dbus::utility::MapperEndPoints{
            fabricSwitchPath("FabricB", "Switch_0"),
            fabricSwitchPath("FabricA", "Switch_0")});

    EXPECT_EQ(asyncResp->res.jsonValue["Links"]["Switches"],
              switchLinks({"/redfish/v1/Fabrics/FabricA/Switches/Switch_0",
                           "/redfish/v1/Fabrics/FabricB/Switches/Switch_0"}));
}

// The other links of the chassis are filled out by other helpers and must
// survive.
TEST(ChassisFabricSwitches, OtherLinksOfTheChassisArePreserved)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    asyncResp->res.jsonValue["Links"]["Processors"] = nlohmann::json::array();
    asyncResp->res.jsonValue["Links"]["Processors"].push_back(
        {{"@odata.id",
          "/redfish/v1/Systems/HGX_Baseboard_0/Processors/GPU_1"}});

    afterGetChassisFabricSwitches(
        asyncResp, testChassisPath, boost::system::error_code{},
        dbus::utility::MapperEndPoints{
            fabricSwitchPath("HGX_PCIeTopology_1", "ConnectX_Switch_1")});

    EXPECT_EQ(asyncResp->res.jsonValue["Links"]["Processors"],
              switchLinks({"/redfish/v1/Systems/HGX_Baseboard_0/Processors/"
                           "GPU_1"}));
    EXPECT_EQ(asyncResp->res.jsonValue["Links"]["Switches"],
              switchLinks({"/redfish/v1/Fabrics/HGX_PCIeTopology_1/Switches/"
                           "ConnectX_Switch_1"}));
}

TEST(ChassisFabricSwitches, NoSwitchesOmitsProperty)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();

    afterGetChassisFabricSwitches(asyncResp, testChassisPath,
                                  boost::system::error_code{},
                                  dbus::utility::MapperEndPoints{});

    EXPECT_FALSE(asyncResp->res.jsonValue.contains("Links"));
    EXPECT_EQ(asyncResp->res.result(), boost::beast::http::status::ok);
}

TEST(ChassisFabricSwitches, MapperErrorOmitsProperty)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();

    afterGetChassisFabricSwitches(
        asyncResp, testChassisPath,
        boost::system::errc::make_error_code(boost::system::errc::io_error),
        dbus::utility::MapperEndPoints{
            fabricSwitchPath("HGX_PCIeTopology_0", "ConnectX_Switch_0")});

    EXPECT_FALSE(asyncResp->res.jsonValue.contains("Links"));
    EXPECT_EQ(asyncResp->res.result(), boost::beast::http::status::ok);
}

TEST(ChassisFabricSwitches, NoAssociationOmitsProperty)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();

    afterGetChassisFabricSwitches(
        asyncResp, testChassisPath,
        boost::system::error_code(EBADR, boost::system::generic_category()),
        dbus::utility::MapperEndPoints{});

    EXPECT_FALSE(asyncResp->res.jsonValue.contains("Links"));
    EXPECT_EQ(asyncResp->res.result(), boost::beast::http::status::ok);
}

// A switch path of an unexpected shape costs that switch its link. It must
// not turn the response of the whole chassis into an error.
TEST(ChassisFabricSwitches, UnexpectedPathIsLeftOutAndResponseStaysOk)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();

    afterGetChassisFabricSwitches(
        asyncResp, testChassisPath, boost::system::error_code{},
        dbus::utility::MapperEndPoints{
            fabricSwitchPath("HGX_PCIeTopology_8", "ConnectX_Switch_1"),
            "/xyz/openbmc_project/inventory/system/chassis/HGX_ConnectX_1/"
            "Switch_0",
            fabricSwitchPath("HGX_PCIeTopology_1", "ConnectX_Switch_1")});

    EXPECT_EQ(asyncResp->res.jsonValue["Links"]["Switches"],
              switchLinks({"/redfish/v1/Fabrics/HGX_PCIeTopology_1/Switches/"
                           "ConnectX_Switch_1",
                           "/redfish/v1/Fabrics/HGX_PCIeTopology_8/Switches/"
                           "ConnectX_Switch_1"}));
    EXPECT_FALSE(asyncResp->res.jsonValue.contains("error"));
    EXPECT_EQ(asyncResp->res.result(), boost::beast::http::status::ok);
}

TEST(ChassisFabricSwitches, OnlyUnexpectedPathsOmitProperty)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();

    afterGetChassisFabricSwitches(
        asyncResp, testChassisPath, boost::system::error_code{},
        dbus::utility::MapperEndPoints{"/ConnectX_Switch_1", "/"});

    EXPECT_FALSE(asyncResp->res.jsonValue.contains("Links"));
    EXPECT_FALSE(asyncResp->res.jsonValue.contains("error"));
    EXPECT_EQ(asyncResp->res.result(), boost::beast::http::status::ok);
}

nlohmann::json resolvedType(nlohmann::json oemNvidia)
{
    resolveNvidiaOemChassisType(oemNvidia, "/redfish/v1/Chassis/Test");
    return oemNvidia["@odata.type"];
}

TEST(ResolveNvidiaOemChassisType, SmaWithPowerSmoothing)
{
    EXPECT_EQ(resolvedType({{"LastResetReasons", nlohmann::json::array()},
                            {"ErrorInjection", nlohmann::json::object()},
                            {"PowerSmoothing", nlohmann::json::object()}}),
              "#NvidiaChassis.v1_12_0.NvidiaSMAChassis");
}

TEST(ResolveNvidiaOemChassisType, SmaWithoutPowerSmoothing)
{
    EXPECT_EQ(resolvedType({{"LastResetReasons", nlohmann::json::array()},
                            {"ErrorInjection", nlohmann::json::object()}}),
              "#NvidiaChassis.v1_12_0.NvidiaSMAChassis");
}

TEST(ResolveNvidiaOemChassisType, ReplacesTypeWrittenEarlier)
{
    EXPECT_EQ(resolvedType(
                  {{"@odata.type", "#NvidiaChassis.v1_10_0.NvidiaSMAChassis"},
                   {"LastResetReasons", nlohmann::json::array()}}),
              "#NvidiaChassis.v1_12_0.NvidiaSMAChassis");
}

TEST(ResolveNvidiaOemChassisType, RoT)
{
    EXPECT_EQ(resolvedType(
                  {{"AutomaticBackgroundCopyEnabled", false},
                   {"IrreversibleConfigEnabled", false},
                   {"RoTProtectedComponents", nlohmann::json::object()}}),
              "#NvidiaChassis.v1_12_0.NvidiaRoTChassis");
}

TEST(ResolveNvidiaOemChassisType, Cbc)
{
    EXPECT_EQ(resolvedType({{"ChassisPhysicalSlotNumber", 1},
                            {"ComputeTrayIndex", 2},
                            {"RevisionId", 3},
                            {"TopologyId", 4}}),
              "#NvidiaChassis.v1_4_0.NvidiaCBCChassis");
}

TEST(ResolveNvidiaOemChassisType, Generic)
{
    EXPECT_EQ(resolvedType({{"HardwareWriteProtectedControl", true},
                            {"StaticPowerHint", nlohmann::json::object()}}),
              "#NvidiaChassis.v1_16_0.NvidiaChassis");
}

TEST(ResolveNvidiaOemChassisType, SharedOrUnknownMembersOnlyAreGeneric)
{
    EXPECT_EQ(resolvedType({{"InbandUpdatePolicyEnabled", true}}),
              "#NvidiaChassis.v1_16_0.NvidiaChassis");
    EXPECT_EQ(resolvedType({{"NotInTheSchema", 1}}),
              "#NvidiaChassis.v1_16_0.NvidiaChassis");
    EXPECT_EQ(resolvedType(nlohmann::json::object()),
              "#NvidiaChassis.v1_16_0.NvidiaChassis");
}

TEST(ResolveNvidiaOemChassisType, DerivedTypeWinsOverGenericMembers)
{
    EXPECT_EQ(resolvedType({{"HardwareWriteProtectedControl", true},
                            {"ErrorInjection", nlohmann::json::object()}}),
              "#NvidiaChassis.v1_12_0.NvidiaSMAChassis");
}

TEST(ResolveNvidiaOemChassisType, NoMembersAreUndeclaredForOneType)
{
    nlohmann::json sma = {{"LastResetReasons", nlohmann::json::array()},
                          {"ErrorInjection", nlohmann::json::object()},
                          {"PowerSmoothing", nlohmann::json::object()}};
    EXPECT_TRUE(resolveNvidiaOemChassisType(sma, "").empty());

    nlohmann::json rot = {{"AutomaticBackgroundCopyEnabled", false},
                          {"BackgroundCopyStatus", "Completed"},
                          {"ManualBootModeEnabled", false}};
    EXPECT_TRUE(resolveNvidiaOemChassisType(rot, "").empty());

    nlohmann::json generic = {{"SKU", "x"},
                              {"HardwareWriteProtected", true},
                              {"InbandUpdatePolicyEnabled", true}};
    EXPECT_TRUE(resolveNvidiaOemChassisType(generic, "").empty());
}

// One response with members of NvidiaChassis, NvidiaSMAChassis and
// NvidiaRoTChassis. No type declares all of them; the type and the reported
// members must not depend on the order the members were added in.
TEST(ResolveNvidiaOemChassisType, MembersOfSeveralTypes)
{
    const std::vector<std::pair<std::string, nlohmann::json>> members = {
        {"SKU", "x"},                                 // NvidiaChassis
        {"HardwareWriteProtected", true},             // NvidiaChassis
        {"PowerSmoothing", nlohmann::json::object()}, // NvidiaSMAChassis
        {"ErrorInjection", nlohmann::json::object()}, // NvidiaSMAChassis
        {"ManualBootModeEnabled", false},             // NvidiaRoTChassis
        {"AutomaticBackgroundCopyEnabled", true},     // NvidiaChassis, RoT
    };
    const std::vector<std::string> expectedUndeclared = {
        "AutomaticBackgroundCopyEnabled", "HardwareWriteProtected",
        "ManualBootModeEnabled", "SKU"};

    for (bool reversed : {false, true})
    {
        crow::Response res;
        res.jsonValue["@odata.id"] = "/redfish/v1/Chassis/Test";
        nlohmann::json& oemNvidia = res.jsonValue["Oem"]["Nvidia"];
        oemNvidia["@odata.type"] = "#NvidiaChassis.v1_10_0.NvidiaSMAChassis";
        for (size_t i = 0; i < members.size(); i++)
        {
            const auto& [name, value] =
                members[reversed ? members.size() - 1 - i : i];
            oemNvidia[name] = value;
        }

        nlohmann::json copy = oemNvidia;
        EXPECT_EQ(resolveNvidiaOemChassisType(copy, ""), expectedUndeclared);

        finishChassisOemResponse(nullptr, res);
        EXPECT_EQ(res.jsonValue["Oem"]["Nvidia"]["@odata.type"],
                  "#NvidiaChassis.v1_12_0.NvidiaSMAChassis");
        EXPECT_EQ(res.jsonValue["Oem"]["Nvidia"].size(), members.size() + 1);
    }
}

// IO_Board_SMA on the VR-NVL72 tray BMC.
TEST(ResolveNvidiaOemChassisType, SmaWithGenericMember)
{
    nlohmann::json oemNvidia = {{"ErrorInjection", nlohmann::json::object()},
                                {"HostManagementNetworkAccess", true},
                                {"LastResetReasons", nlohmann::json::array()}};
    EXPECT_EQ(resolveNvidiaOemChassisType(oemNvidia, ""),
              std::vector<std::string>{"HostManagementNetworkAccess"});
    EXPECT_EQ(oemNvidia["@odata.type"],
              "#NvidiaChassis.v1_12_0.NvidiaSMAChassis");
}

TEST(ResolveNvidiaOemChassisType, NonObjectIsLeftAlone)
{
    nlohmann::json oemNvidia = nlohmann::json::array();
    resolveNvidiaOemChassisType(oemNvidia, "/redfish/v1/Chassis/Test");
    EXPECT_EQ(oemNvidia, nlohmann::json::array());
}

TEST(FinishChassisOemResponse, SetsTypeAndCallsNextHandler)
{
    crow::Response res;
    res.jsonValue["Oem"]["Nvidia"]["ErrorInjection"]["@odata.id"] = "x";
    bool called = false;
    finishChassisOemResponse([&called](crow::Response&) { called = true; },
                             res);
    EXPECT_TRUE(called);
    EXPECT_EQ(res.jsonValue["Oem"]["Nvidia"]["@odata.type"],
              "#NvidiaChassis.v1_12_0.NvidiaSMAChassis");
}

TEST(FinishChassisOemResponse, RemovesTypeOnlyObject)
{
    crow::Response res;
    res.jsonValue["Id"] = "Test";
    res.jsonValue["Oem"]["Nvidia"] = nlohmann::json::object();
    finishChassisOemResponse(nullptr, res);
    EXPECT_FALSE(res.jsonValue.contains("Oem"));
}

nlohmann::json chassisWithOemType(const nlohmann::json& oemType)
{
    nlohmann::json chassis;
    chassis["PowerState"] = "On";
    chassis["Oem"]["Nvidia"]["@odata.type"] = oemType;
    return chassis;
}

TEST(RemoveSmaChassisPowerState, RemovesFromSmaChassis)
{
    nlohmann::json chassis =
        chassisWithOemType("#NvidiaChassis.v1_12_0.NvidiaSMAChassis");
    chassis["Oem"]["Nvidia"]["ErrorInjection"] = nlohmann::json::object();
    removeSmaChassisPowerState(chassis);
    EXPECT_FALSE(chassis.contains("PowerState"));
    EXPECT_TRUE(chassis["Oem"]["Nvidia"].contains("ErrorInjection"));
}

TEST(RemoveSmaChassisPowerState, KeepsOtherChassisTypes)
{
    for (const char* oemType : {"#NvidiaChassis.v1_16_0.NvidiaChassis",
                                "#NvidiaChassis.v1_12_0.NvidiaRoTChassis",
                                "#NvidiaChassis.v1_4_0.NvidiaCBCChassis"})
    {
        nlohmann::json chassis = chassisWithOemType(oemType);
        removeSmaChassisPowerState(chassis);
        EXPECT_EQ(chassis["PowerState"], "On") << oemType;
    }
}

TEST(RemoveSmaChassisPowerState, KeepsWithoutStringOemType)
{
    nlohmann::json noOem;
    noOem["PowerState"] = "On";
    removeSmaChassisPowerState(noOem);
    EXPECT_EQ(noOem["PowerState"], "On");

    nlohmann::json oemNotObject = noOem;
    oemNotObject["Oem"] = "x";
    removeSmaChassisPowerState(oemNotObject);
    EXPECT_EQ(oemNotObject["PowerState"], "On");

    nlohmann::json noNvidia = noOem;
    noNvidia["Oem"] = nlohmann::json::object();
    removeSmaChassisPowerState(noNvidia);
    EXPECT_EQ(noNvidia["PowerState"], "On");

    nlohmann::json nvidiaNotObject = noOem;
    nvidiaNotObject["Oem"]["Nvidia"] = 1;
    removeSmaChassisPowerState(nvidiaNotObject);
    EXPECT_EQ(nvidiaNotObject["PowerState"], "On");

    nlohmann::json noType = noOem;
    noType["Oem"]["Nvidia"]["ErrorInjection"] = nlohmann::json::object();
    removeSmaChassisPowerState(noType);
    EXPECT_EQ(noType["PowerState"], "On");

    nlohmann::json typeNotString = chassisWithOemType(1);
    removeSmaChassisPowerState(typeNotString);
    EXPECT_EQ(typeNotString["PowerState"], "On");

    nlohmann::json notObject = nlohmann::json::array();
    removeSmaChassisPowerState(notObject);
    EXPECT_EQ(notObject, nlohmann::json::array());
}

TEST(RemoveSmaChassisPowerState, SmaWithoutPowerStateIsUnchanged)
{
    nlohmann::json chassis =
        chassisWithOemType("#NvidiaChassis.v1_12_0.NvidiaSMAChassis");
    chassis.erase("PowerState");
    const nlohmann::json before = chassis;
    removeSmaChassisPowerState(chassis);
    EXPECT_EQ(chassis, before);
}

TEST(FinishChassisOemResponse, SmaPowerStateFollowsBuildOption)
{
    crow::Response res;
    res.jsonValue["PowerState"] = "On";
    res.jsonValue["Oem"]["Nvidia"]["ErrorInjection"]["@odata.id"] = "x";
    finishChassisOemResponse(nullptr, res);
    EXPECT_EQ(res.jsonValue["Oem"]["Nvidia"]["@odata.type"],
              "#NvidiaChassis.v1_12_0.NvidiaSMAChassis");
    EXPECT_EQ(res.jsonValue.contains("PowerState"),
              BMCWEB_NVIDIA_SMA_CHASSIS_POWERSTATE);
}

TEST(FinishChassisOemResponse, KeepsPowerStateOnOtherChassis)
{
    crow::Response generic;
    generic.jsonValue["PowerState"] = "On";
    generic.jsonValue["Oem"]["Nvidia"]["StaticPowerHint"] =
        nlohmann::json::object();
    finishChassisOemResponse(nullptr, generic);
    EXPECT_EQ(generic.jsonValue["PowerState"], "On");

    crow::Response noOem;
    noOem.jsonValue["PowerState"] = "On";
    finishChassisOemResponse(nullptr, noOem);
    EXPECT_EQ(noOem.jsonValue["PowerState"], "On");
}

// Members of each NvidiaChassis derived type and its newest version, read
// from the CSDL that bmcweb serves.
struct CsdlType
{
    std::set<std::string> members;
    std::pair<int, int> newest{-1, -1};
    std::string newestNamespace;
};

std::pair<int, int> csdlVersion(std::string_view ns)
{
    // NvidiaChassis.v1_<minor>_<errata>
    constexpr std::pair<int, int> invalid{-1, -1};
    const size_t v = ns.find(".v1_");
    if (v == std::string_view::npos)
    {
        return invalid;
    }
    const std::string_view rest = ns.substr(v + 4);
    const size_t sep = rest.find('_');
    if (sep == std::string_view::npos)
    {
        return invalid;
    }
    const std::string_view minorStr = rest.substr(0, sep);
    const std::string_view errataStr = rest.substr(sep + 1);
    int minor = 0;
    int errata = 0;
    if (std::from_chars(minorStr.begin(), minorStr.end(), minor).ec !=
            std::errc() ||
        std::from_chars(errataStr.begin(), errataStr.end(), errata).ec !=
            std::errc())
    {
        return invalid;
    }
    return {minor, errata};
}

std::map<std::string, CsdlType> readNvidiaChassisCsdl(
    const std::filesystem::path& file)
{
    std::map<std::string, CsdlType> types;
    tinyxml2::XMLDocument doc;
    if (doc.LoadFile(file.c_str()) != tinyxml2::XML_SUCCESS)
    {
        return types;
    }
    const tinyxml2::XMLElement* edmx = doc.RootElement();
    const tinyxml2::XMLElement* services =
        edmx == nullptr ? nullptr
                        : edmx->FirstChildElement("edmx:DataServices");
    if (services == nullptr)
    {
        return types;
    }
    for (const tinyxml2::XMLElement* schema =
             services->FirstChildElement("Schema");
         schema != nullptr; schema = schema->NextSiblingElement("Schema"))
    {
        const char* ns = schema->Attribute("Namespace");
        if (ns == nullptr || csdlVersion(ns).first < 0)
        {
            continue;
        }
        for (const tinyxml2::XMLElement* type =
                 schema->FirstChildElement("ComplexType");
             type != nullptr; type = type->NextSiblingElement("ComplexType"))
        {
            const char* name = type->Attribute("Name");
            if (name == nullptr || !std::string_view(name).ends_with("Chassis"))
            {
                continue;
            }
            CsdlType& entry = types[name];
            if (csdlVersion(ns) > entry.newest)
            {
                entry.newest = csdlVersion(ns);
                entry.newestNamespace = ns;
            }
            for (const tinyxml2::XMLElement* prop = type->FirstChildElement();
                 prop != nullptr; prop = prop->NextSiblingElement())
            {
                const std::string_view tag = prop->Name();
                const char* propName = prop->Attribute("Name");
                if (propName != nullptr &&
                    (tag == "Property" || tag == "NavigationProperty"))
                {
                    entry.members.emplace(propName);
                }
            }
        }
    }
    return types;
}

constexpr std::array<std::pair<NvidiaOemChassisFamily, std::string_view>, 4>
    csdlTypeNames{{
        {NvidiaOemChassisFamily::Generic, "NvidiaChassis"},
        {NvidiaOemChassisFamily::Sma, "NvidiaSMAChassis"},
        {NvidiaOemChassisFamily::RoT, "NvidiaRoTChassis"},
        {NvidiaOemChassisFamily::Cbc, "NvidiaCBCChassis"},
    }};

TEST(NvidiaOemChassisMembers, MatchCsdl)
{
    const std::filesystem::path csdl =
        std::filesystem::path(__FILE__).parent_path() /
        "../../../../redfish-core/schema/oem/nvidia/csdl/NvidiaChassis_v1.xml";
    std::error_code ec;
    if (!std::filesystem::exists(csdl, ec))
    {
        // Only available when run from a source tree, e.g. meson test.
        GTEST_SKIP() << "CSDL not found: " << csdl;
    }
    const std::map<std::string, CsdlType> types = readNvidiaChassisCsdl(csdl);

    for (const auto& [family, typeName] : csdlTypeNames)
    {
        auto type = types.find(std::string(typeName));
        ASSERT_NE(type, types.end()) << typeName;

        // The emitted type is the newest version of the derived type.
        EXPECT_EQ(nvidiaOemChassisType(family),
                  "#" + type->second.newestNamespace + "." +
                      std::string(typeName));

        if (family == NvidiaOemChassisFamily::Generic)
        {
            continue;
        }
        // Every member the CSDL declares on a derived type is mapped to it;
        // NvidiaRoTChassis also declares the shared members.
        for (const std::string& name : type->second.members)
        {
            if (family == NvidiaOemChassisFamily::RoT &&
                std::ranges::find(nvidiaOemChassisSharedMembers, name) !=
                    nvidiaOemChassisSharedMembers.end())
            {
                continue;
            }
            const auto* member = std::ranges::find(
                nvidiaOemChassisMembers, name, &NvidiaOemChassisMember::name);
            ASSERT_NE(member, nvidiaOemChassisMembers.end())
                << typeName << "." << name;
            EXPECT_EQ(member->family, family) << typeName << "." << name;
        }
    }

    const CsdlType& generic = types.at("NvidiaChassis");

    // Every table entry is declared by its type, and not by NvidiaChassis,
    // where it would select the wrong type.
    for (const NvidiaOemChassisMember& member : nvidiaOemChassisMembers)
    {
        const auto* typeName = std::ranges::find(
            csdlTypeNames, member.family,
            &std::pair<NvidiaOemChassisFamily, std::string_view>::first);
        ASSERT_NE(typeName, csdlTypeNames.end());
        auto type = types.find(std::string(typeName->second));
        ASSERT_NE(type, types.end());
        EXPECT_TRUE(type->second.members.contains(std::string(member.name)))
            << typeName->second << "." << member.name;
        EXPECT_FALSE(generic.members.contains(std::string(member.name)))
            << "NvidiaChassis." << member.name;
    }

    // Shared members are declared by both NvidiaChassis and NvidiaRoTChassis.
    const CsdlType& rot = types.at("NvidiaRoTChassis");
    for (std::string_view shared : nvidiaOemChassisSharedMembers)
    {
        EXPECT_TRUE(generic.members.contains(std::string(shared))) << shared;
        EXPECT_TRUE(rot.members.contains(std::string(shared))) << shared;
    }
}

TEST(AssemblySortKey, NumericIdsAndFallback)
{
    nlohmann::json arr = nlohmann::json::array();
    std::vector<AssemblySortKey> keys;
    for (const std::string id : {"10", "", "12abc", "2"})
    {
        insertSortedById(arr, keys, id, "/assembly/" + id,
                         nlohmann::json::object());
    }
    constexpr uint64_t last = std::numeric_limits<uint64_t>::max();
    const std::vector<AssemblySortKey> expected = {
        {2, "/assembly/2"},
        {10, "/assembly/10"},
        {last, "/assembly/"},
        {last, "/assembly/12abc"}};
    EXPECT_EQ(keys, expected);
}

// Same steps as updateAssemblies(): insert each reply by its D-Bus id and
// path, then set MemberId to the array index. Apply the OEM reply before later
// inserts move the element (the worst case).
void addAssemblyAndOem(nlohmann::json& arr, std::vector<AssemblySortKey>& keys,
                       const std::string& id, const std::string& objPath,
                       const std::string& vendor,
                       bool includePhysicalContext = true)
{
    nlohmann::json element;
    element["Name"] = "Assembly" + id;
    element["MemberId"] = id;
    if (includePhysicalContext)
    {
        element["PhysicalContext"] = "Board";
    }
    insertSortedById(arr, keys, id, objPath, element);
    for (std::size_t idx = 0; idx < arr.size(); ++idx)
    {
        arr[idx]["MemberId"] = std::to_string(idx);
    }
    ASSERT_TRUE(applyOemAssemblyForPath(
        arr, keys, objPath,
        std::vector<AssemblyFruProperty>{{"BOARD_INFO_AM", vendor}}));
}

// Every reply order of ids with and without gaps. Each element must get the
// OEM data of its own D-Bus id, and MemberId must be the array index.
TEST(AssemblyOemLookup, MatchesDbusIdInEveryReplyOrder)
{
    const std::vector<std::vector<std::string>> idSets = {
        {"0", "1", "2"}, {"0", "2"}, {"1", "2", "3"}, {"0", "2", "10"}};
    for (const std::vector<std::string>& ids : idSets)
    {
        std::vector<std::size_t> order(ids.size());
        std::iota(order.begin(), order.end(), 0);
        do
        {
            nlohmann::json arr = nlohmann::json::array();
            std::vector<AssemblySortKey> keys;
            for (std::size_t i : order)
            {
                addAssemblyAndOem(arr, keys, ids[i],
                                  "/assembly/Assembly" + ids[i], ids[i]);
            }
            ASSERT_EQ(arr.size(), ids.size());
            for (std::size_t idx = 0; idx < arr.size(); ++idx)
            {
                EXPECT_EQ(arr[idx]["Name"], "Assembly" + ids[idx]);
                EXPECT_EQ(arr[idx]["MemberId"], std::to_string(idx));
                EXPECT_EQ(arr[idx]["Oem"]["Nvidia"]["VendorData"],
                          nlohmann::json::array({ids[idx]}));
            }
        } while (std::ranges::next_permutation(order).found);
    }
}

// The sparse case from DGXOPENBMC-25716 (ids 0 and 2): the old match on
// MemberId finds nothing for id 2, so that element lost Oem.Nvidia.
TEST(AssemblyOemLookup, SparseIdIsNotFoundByMemberId)
{
    nlohmann::json arr = nlohmann::json::array();
    std::vector<AssemblySortKey> keys;
    addAssemblyAndOem(arr, keys, "2", "/assembly/Assembly2", "2");
    addAssemblyAndOem(arr, keys, "0", "/assembly/Assembly0", "0");

    ASSERT_EQ(arr.size(), 2U);
    EXPECT_EQ(arr[1]["Name"], "Assembly2");
    EXPECT_EQ(arr[1]["MemberId"], "1");
    EXPECT_FALSE(isAssemblyAtIndex(keys, 0, "/assembly/Assembly2"));
    EXPECT_TRUE(isAssemblyAtIndex(keys, 1, "/assembly/Assembly2"));
    EXPECT_EQ(arr[1]["Oem"]["Nvidia"]["VendorData"],
              nlohmann::json::array({"2"}));
    for (const nlohmann::json& element : arr)
    {
        EXPECT_NE(element["MemberId"], "2");
    }
}

TEST(AssemblyOemLookup, EqualSortKeysKeepTheirOwnVendorData)
{
    nlohmann::json arr = nlohmann::json::array();
    std::vector<AssemblySortKey> keys;
    addAssemblyAndOem(arr, keys, "", "/assembly/first", "first");
    addAssemblyAndOem(arr, keys, "", "/assembly/second", "second");

    ASSERT_EQ(arr.size(), 2U);
    ASSERT_EQ(keys.size(), 2U);
    EXPECT_EQ(keys[0].second, "/assembly/first");
    EXPECT_EQ(keys[1].second, "/assembly/second");
    EXPECT_EQ(arr[0]["Oem"]["Nvidia"]["VendorData"],
              nlohmann::json::array({"first"}));
    EXPECT_EQ(arr[1]["Oem"]["Nvidia"]["VendorData"],
              nlohmann::json::array({"second"}));
}

TEST(AssemblyOemLookup, MissingPhysicalContextStaysAbsent)
{
    nlohmann::json arr = nlohmann::json::array();
    std::vector<AssemblySortKey> keys;
    addAssemblyAndOem(arr, keys, "0", "/assembly/Assembly0", "first");
    addAssemblyAndOem(arr, keys, "2", "/assembly/Assembly2", "ignored", false);

    ASSERT_EQ(arr.size(), 2U);
    EXPECT_FALSE(arr[1].contains("PhysicalContext"));
    EXPECT_EQ(arr[1]["Oem"]["Nvidia"]["VendorData"], nlohmann::json::array());
}

} // namespace
} // namespace redfish::nvidia_chassis_utils
