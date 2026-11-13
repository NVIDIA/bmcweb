/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION &
 * AFFILIATES. All rights reserved. SPDX-License-Identifier: Apache-2.0
 */
#include "bmcweb_config.h"

#include "ports.hpp"
#include "utils/nvidia_ports_utils.hpp"

#include <asm-generic/errno.h>

#include <boost/system/error_code.hpp>
#include <nlohmann/json.hpp>

#include <cerrno>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace redfish::nvidia_ports_utils
{
namespace
{

// A port as getLldpStatus() leaves it before any LLDP data is read.
nlohmann::json portWithLldpDefaults()
{
    nlohmann::json json;
    json["Id"] = "NVLinkManagement_0";
    initializeMandatoryLldpTlvFields(json["Ethernet"][lldpReceive]);
    initializeMandatoryLldpTlvFields(json["Ethernet"][lldpTransmit]);
    json["Oem"]["Nvidia"]["@odata.type"] = "#NvidiaPort.v1_0_0.NvidiaPort";
    json["Oem"]["Nvidia"]["LLDP"]["RXDataStream"] = "";
    json["Oem"]["Nvidia"]["LLDP"]["TXDataStream"] = "";
    return json;
}

TEST(RemoveLldpDefaultsFromPortJson, NVLinkDropsAllDefaults)
{
    nlohmann::json json = portWithLldpDefaults();

    removeLldpDefaultsFromPortJson(json, "NVLink");

    EXPECT_EQ(json, nlohmann::json({{"Id", "NVLinkManagement_0"}}));
}

TEST(RemoveLldpDefaultsFromPortJson, PCIeDropsAllDefaults)
{
    nlohmann::json json = portWithLldpDefaults();

    removeLldpDefaultsFromPortJson(json, "PCIe");

    EXPECT_EQ(json, nlohmann::json({{"Id", "NVLinkManagement_0"}}));
}

TEST(RemoveLldpDefaultsFromPortJson, EthernetAndInfiniBandUnchanged)
{
    for (const char* protocol : {"Ethernet", "InfiniBand", ""})
    {
        nlohmann::json json = portWithLldpDefaults();

        removeLldpDefaultsFromPortJson(json, protocol);

        EXPECT_EQ(json, portWithLldpDefaults()) << protocol;
    }
}

TEST(RemoveLldpDefaultsFromPortJson, RealLldpDataKept)
{
    nlohmann::json json = portWithLldpDefaults();
    json["Ethernet"][lldpReceive]["ChassisId"] = "c0:ff:ee:00:00:01";
    json["Oem"]["Nvidia"]["LLDP"]["RXDataStream"] = "AQID";

    removeLldpDefaultsFromPortJson(json, "NVLink");

    // Only the transmit side still held the defaults.
    EXPECT_FALSE(json["Ethernet"].contains(lldpTransmit));
    EXPECT_EQ(json["Ethernet"][lldpReceive]["ChassisId"], "c0:ff:ee:00:00:01");
    EXPECT_EQ(json["Oem"]["Nvidia"]["LLDP"],
              nlohmann::json({{"RXDataStream", "AQID"}}));
}

TEST(RemoveLldpDefaultsFromPortJson, OneStreamFilledOtherRemoved)
{
    nlohmann::json json = portWithLldpDefaults();
    json["Oem"]["Nvidia"]["LLDP"]["TXDataStream"] = "BAUG";

    removeLldpDefaultsFromPortJson(json, "PCIe");

    EXPECT_EQ(json["Oem"]["Nvidia"]["LLDP"],
              nlohmann::json({{"TXDataStream", "BAUG"}}));
}

TEST(RemoveLldpDefaultsFromPortJson, OtherKeysKept)
{
    nlohmann::json json = portWithLldpDefaults();
    json["Ethernet"]["LLDPEnabled"] = false;
    json["Oem"]["Nvidia"]["PortConnectionState"] = "Connected";

    removeLldpDefaultsFromPortJson(json, "NVLink");

    EXPECT_EQ(json["Ethernet"], nlohmann::json({{"LLDPEnabled", false}}));
    EXPECT_FALSE(json["Oem"]["Nvidia"].contains("LLDP"));
    EXPECT_EQ(json["Oem"]["Nvidia"]["PortConnectionState"], "Connected");
}

TEST(RemoveLldpDefaultsFromPortJson, NotAnObjectNoChange)
{
    nlohmann::json json = nullptr;

    removeLldpDefaultsFromPortJson(json, "NVLink");

    EXPECT_TRUE(json.is_null());
}

// A ConnectX port as getLldpStatus() leaves it before any LLDP data is read.
nlohmann::json connectXPortWithLldpDefaults(const char* protocol)
{
    nlohmann::json json = portWithLldpDefaults();
    json["Id"] = "Port_0";
    json["PortProtocol"] = protocol;
    return json;
}

TEST(RemoveLldpDefaultsWithoutLldpModes, MissingAssociationDropsAllDefaults)
{
    const boost::system::error_code missing(EBADR,
                                            boost::system::system_category());
    for (const char* protocol : {"Ethernet", "InfiniBand"})
    {
        nlohmann::json json = connectXPortWithLldpDefaults(protocol);

        removeLldpDefaultsWithoutLldpModes(json, missing, {});

        EXPECT_EQ(json, nlohmann::json(
                            {{"Id", "Port_0"}, {"PortProtocol", protocol}}))
            << protocol;
    }
}

TEST(RemoveLldpDefaultsWithoutLldpModes, EmptyAssociationDropsAllDefaults)
{
    nlohmann::json json = connectXPortWithLldpDefaults("Ethernet");

    removeLldpDefaultsWithoutLldpModes(json, {}, {});

    EXPECT_EQ(json,
              nlohmann::json({{"Id", "Port_0"}, {"PortProtocol", "Ethernet"}}));
}

TEST(RemoveLldpDefaultsWithoutLldpModes, LldpModesPresentUnchanged)
{
    nlohmann::json json = connectXPortWithLldpDefaults("InfiniBand");
    const std::vector<std::string> endpoints = {
        "/xyz/openbmc_project/inventory/system/chassis/CX_0/NetworkAdapters/"
        "NIC_0/Settings/Oem/Nvidia/LLDPModes"};

    removeLldpDefaultsWithoutLldpModes(json, {}, endpoints);

    EXPECT_EQ(json, connectXPortWithLldpDefaults("InfiniBand"));
}

TEST(RemoveLldpDefaultsWithoutLldpModes, OtherDbusErrorUnchanged)
{
    nlohmann::json json = connectXPortWithLldpDefaults("Ethernet");
    const boost::system::error_code failed(EIO,
                                           boost::system::system_category());

    removeLldpDefaultsWithoutLldpModes(json, failed, {});

    EXPECT_EQ(json, connectXPortWithLldpDefaults("Ethernet"));
}

TEST(RemoveLldpDefaultsWithoutLldpModes, RealLldpDataKept)
{
    nlohmann::json json = connectXPortWithLldpDefaults("Ethernet");
    json["Ethernet"][lldpReceive]["SystemName"] = "switch-a";
    json["Oem"]["Nvidia"]["LLDP"]["RXDataStream"] = "0207";
    const boost::system::error_code missing(EBADR,
                                            boost::system::system_category());

    removeLldpDefaultsWithoutLldpModes(json, missing, {});

    // Only the transmit side and the TX stream still held the defaults.
    EXPECT_FALSE(json["Ethernet"].contains(lldpTransmit));
    EXPECT_EQ(json["Ethernet"][lldpReceive]["SystemName"], "switch-a");
    EXPECT_EQ(json["Oem"]["Nvidia"]["LLDP"],
              nlohmann::json({{"RXDataStream", "0207"}}));
    EXPECT_EQ(json["Oem"]["Nvidia"]["@odata.type"],
              "#NvidiaPort.v1_0_0.NvidiaPort");
}

TEST(ApplyPortLldpDefaultsOption, MissingAssociationFollowsBuildOption)
{
    nlohmann::json json = connectXPortWithLldpDefaults("Ethernet");
    const boost::system::error_code missing(EBADR,
                                            boost::system::system_category());

    applyPortLldpDefaultsOption(json, missing, {});

    // Enabled (the default) keeps today's output; disabled drops the defaults.
    const nlohmann::json expected =
        BMCWEB_NVIDIA_PORT_LLDP_DEFAULTS
            ? connectXPortWithLldpDefaults("Ethernet")
            : nlohmann::json({{"Id", "Port_0"}, {"PortProtocol", "Ethernet"}});
    EXPECT_EQ(json, expected);
}

TEST(ApplyPortLldpDefaultsOption, LldpModesPresentUnchanged)
{
    nlohmann::json json = connectXPortWithLldpDefaults("Ethernet");
    const std::vector<std::string> endpoints = {
        "/xyz/openbmc_project/inventory/system/chassis/CX_0/NetworkAdapters/"
        "NIC_0/Settings/Oem/Nvidia/LLDPModes"};

    applyPortLldpDefaultsOption(json, {}, endpoints);

    EXPECT_EQ(json, connectXPortWithLldpDefaults("Ethernet"));
}

} // namespace
} // namespace redfish::nvidia_ports_utils
