// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES.
// All rights reserved.

#include "bmcweb_config.h"

#include "app.hpp"
#include "async_resp.hpp"
#include "dbus_utility.hpp"
#include "error_messages.hpp"
#include "http_request.hpp"
#include "http_response.hpp"
#include "nvidia_nst.hpp"
#include "nvidia_nst_manifest.hpp"
#include "utils/json_utils.hpp"

#include <asm-generic/errno.h>

#include <boost/beast/http/field.hpp>
#include <boost/beast/http/status.hpp>
#include <boost/beast/http/verb.hpp>
#include <boost/system/error_code.hpp>
#include <nlohmann/json.hpp>

#include <array>
#include <cerrno>
#include <cstdint>
#include <format>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <gtest/gtest.h>

// Read an optional the way clang-tidy (bugprone-unchecked-optional-access)
// can prove safe: an empty optional fails the test and yields a default.
template <typename T>
const T& req(const std::optional<T>& o)
{
    if (!o)
    {
        ADD_FAILURE() << "optional is empty";
        static const T empty{};
        return empty;
    }
    return *o;
}

namespace redfish::nvidia_nst
{
namespace
{

TEST(NvidiaNstManagerLink, ManagerOemLinksTheResource)
{
    nlohmann::json oemNvidia = nlohmann::json::object();
    oemNvidia["DOT"]["@odata.id"] = "/redfish/v1/Managers/bmc/Oem/Nvidia/DOT";
    addManagerLink(oemNvidia, "bmc");

    EXPECT_EQ(oemNvidia["NST"]["@odata.id"],
              "/redfish/v1/Managers/bmc/Oem/Nvidia/NST");
    EXPECT_EQ(oemNvidia["DOT"]["@odata.id"],
              "/redfish/v1/Managers/bmc/Oem/Nvidia/DOT");
    EXPECT_EQ(oemNvidia["NST"].size(), 1U);
}

// The resource answers only for this bmcweb's Manager, so no other Manager
// links it (and no D-Bus lookup is made for one)
TEST(NvidiaNstManagerLink, OtherManagerHasNoLink)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    addManagerLinkIfPresent(asyncResp, "Other_Manager_0");

    EXPECT_FALSE(asyncResp->res.jsonValue.contains("NST"));
}

TEST(NvidiaNstEndpoint, ParseUdpAndQuicWithPort)
{
    std::optional<Endpoint> ep =
        parseEndpoint("udp://192.168.1.100:9091", telemetrySchemes);
    ASSERT_TRUE(ep);
    EXPECT_EQ(req(ep).scheme, "udp");
    EXPECT_EQ(req(ep).host, "192.168.1.100");
    EXPECT_EQ(req(ep).port, 9091);

    ep = parseEndpoint("quic://collector.example.com:9095", telemetrySchemes);
    ASSERT_TRUE(ep);
    EXPECT_EQ(req(ep).scheme, "quic");
    EXPECT_EQ(req(ep).host, "collector.example.com");
    EXPECT_EQ(req(ep).port, 9095);
}

TEST(NvidiaNstEndpoint, OmittedPortTakesSpecificationDefault)
{
    std::optional<Endpoint> ep =
        parseEndpoint("udp://192.168.1.100", telemetrySchemes);
    ASSERT_TRUE(ep);
    EXPECT_EQ(req(ep).port, defaultPortUdp);

    ep = parseEndpoint("quic://192.168.1.100", telemetrySchemes);
    ASSERT_TRUE(ep);
    EXPECT_EQ(req(ep).port, defaultPortQuic);

    // a scheme outside the specification has no default: the port is
    // mandatory
    EXPECT_EQ(defaultPort("tcp"), 0);
    EXPECT_EQ(defaultPort(""), 0);
}

TEST(NvidiaNstEndpoint, SchemeIsCaseInsensitiveAndRestricted)
{
    std::optional<Endpoint> ep =
        parseEndpoint("UDP://10.0.0.1:1", telemetrySchemes);
    ASSERT_TRUE(ep);
    EXPECT_EQ(req(ep).scheme, "udp");

    EXPECT_FALSE(parseEndpoint("tcp://10.0.0.1:9091", telemetrySchemes));
    constexpr std::array<std::string_view, 1> udpOnly = {schemeUdp};
    EXPECT_FALSE(parseEndpoint("quic://10.0.0.1:9091", udpOnly));
    EXPECT_TRUE(parseEndpoint("udp://10.0.0.1:9091", udpOnly));
    EXPECT_FALSE(parseEndpoint("http://10.0.0.1:9091", telemetrySchemes));
    EXPECT_FALSE(parseEndpoint("://10.0.0.1:9091", telemetrySchemes));
    EXPECT_FALSE(parseEndpoint("10.0.0.1:9091", telemetrySchemes));
    EXPECT_FALSE(parseEndpoint("", telemetrySchemes));
}

TEST(NvidiaNstEndpoint, PortEdgeCases)
{
    EXPECT_TRUE(parseEndpoint("udp://10.0.0.1:1", telemetrySchemes));
    EXPECT_TRUE(parseEndpoint("udp://10.0.0.1:65535", telemetrySchemes));
    EXPECT_FALSE(parseEndpoint("udp://10.0.0.1:0", telemetrySchemes));
    EXPECT_FALSE(parseEndpoint("udp://10.0.0.1:65536", telemetrySchemes));
    EXPECT_FALSE(parseEndpoint("udp://10.0.0.1:999999", telemetrySchemes));
    EXPECT_FALSE(parseEndpoint("udp://10.0.0.1:", telemetrySchemes));
    EXPECT_FALSE(parseEndpoint("udp://10.0.0.1:90a1", telemetrySchemes));
    EXPECT_FALSE(parseEndpoint("udp://10.0.0.1:-1", telemetrySchemes));
}

TEST(NvidiaNstEndpoint, HostForms)
{
    // IPv6 literal must be bracketed
    std::optional<Endpoint> ep =
        parseEndpoint("udp://[fd00::1]:9091", telemetrySchemes);
    ASSERT_TRUE(ep);
    EXPECT_EQ(req(ep).host, "fd00::1");
    EXPECT_EQ(req(ep).port, 9091);

    ep = parseEndpoint("udp://[fd00::1]", telemetrySchemes);
    ASSERT_TRUE(ep);
    EXPECT_EQ(req(ep).host, "fd00::1");
    EXPECT_EQ(req(ep).port, defaultPortUdp);

    EXPECT_FALSE(parseEndpoint("udp://fd00::1:9091", telemetrySchemes));
    EXPECT_FALSE(parseEndpoint("udp://[fd00::1:9091", telemetrySchemes));
    EXPECT_FALSE(parseEndpoint("udp://[10.0.0.1]:9091", telemetrySchemes));
    EXPECT_FALSE(parseEndpoint("udp://[fd00::1]9091", telemetrySchemes));

    // host names
    EXPECT_TRUE(parseEndpoint("udp://collector:9091", telemetrySchemes));
    EXPECT_TRUE(parseEndpoint("udp://c-1.rack2.site:9091", telemetrySchemes));
    EXPECT_FALSE(parseEndpoint("udp://-bad.host:9091", telemetrySchemes));
    EXPECT_FALSE(parseEndpoint("udp://bad-.host:9091", telemetrySchemes));
    EXPECT_FALSE(parseEndpoint("udp://bad..host:9091", telemetrySchemes));
    EXPECT_FALSE(parseEndpoint("udp://bad_host:9091", telemetrySchemes));
    // a malformed IPv4 literal is not a host name (RFC 1123 section 2.1)
    EXPECT_FALSE(parseEndpoint("udp://192.168.1.300:9091", telemetrySchemes));
    EXPECT_FALSE(parseEndpoint("udp://10.0.0:9091", telemetrySchemes));
    EXPECT_TRUE(parseEndpoint("udp://3com.example:9091", telemetrySchemes));
    // no user information
    EXPECT_FALSE(parseEndpoint("udp://user@10.0.0.1:9091", telemetrySchemes));
    EXPECT_FALSE(parseEndpoint("udp://:9091", telemetrySchemes));
    EXPECT_FALSE(parseEndpoint("udp://", telemetrySchemes));

    // no path, query or fragment
    EXPECT_FALSE(parseEndpoint("udp://10.0.0.1:9091/x", telemetrySchemes));
    EXPECT_FALSE(parseEndpoint("udp://10.0.0.1:9091?x=1", telemetrySchemes));
    EXPECT_FALSE(parseEndpoint("udp://10.0.0.1:9091#f", telemetrySchemes));
}

TEST(NvidiaNstEndpoint, HostNameLimits)
{
    std::string label63(63, 'a');
    std::string label64(64, 'a');
    EXPECT_TRUE(validHostName(label63));
    EXPECT_FALSE(validHostName(label64));
    // three 63-character labels and one of 61: 253 characters in all
    std::string longHost =
        label63 + '.' + label63 + '.' + label63 + '.' + std::string(61, 'a');
    EXPECT_EQ(longHost.size(), 253U);
    EXPECT_TRUE(validHostName(longHost));
    EXPECT_FALSE(validHostName(longHost + "d"));
    EXPECT_FALSE(validHostName(""));
    EXPECT_FALSE(validHostName("."));
    EXPECT_FALSE(validHostName("host."));
    EXPECT_FALSE(validHostName("192.168.1.300"));
    EXPECT_TRUE(validHostName("host1"));
}

TEST(NvidiaNstEndpoint, Compose)
{
    EXPECT_EQ(composeEndpoint("udp", "192.168.1.100", 9091),
              "udp://192.168.1.100:9091");
    EXPECT_EQ(composeEndpoint("quic", "collector", 9095),
              "quic://collector:9095");
    EXPECT_EQ(composeEndpoint("udp", "fd00::1", 9091), "udp://[fd00::1]:9091");
    EXPECT_EQ(composeEndpoint("quic", "172.31.13.241", 10002),
              "quic://172.31.13.241:10002");
    // no destination
    EXPECT_EQ(composeEndpoint("udp", "", 9091), "");
    EXPECT_EQ(composeEndpoint("udp", "172.31.13.241", 0), "");
}

TEST(NvidiaNstEndpoint, ComposeParseRoundTrip)
{
    for (std::string_view uri :
         {"udp://192.168.1.100:9091", "quic://collector.example.com:9095",
          "udp://[fd00::1]:1", "quic://10.1.2.3:65535"})
    {
        std::optional<Endpoint> ep = parseEndpoint(uri, telemetrySchemes);
        ASSERT_TRUE(ep) << uri;
        EXPECT_EQ(composeEndpoint(req(ep).scheme, req(ep).host, req(ep).port),
                  uri);
    }
}

TEST(NvidiaNstTransport, Mapping)
{
    // each object has its own enumeration; the values are not interchangeable
    EXPECT_EQ(schemeOfTelemetryTransport(telemetryTransportUdp), "udp");
    EXPECT_EQ(schemeOfTelemetryTransport(telemetryTransportQuicStream), "quic");
    EXPECT_EQ(schemeOfTelemetryTransport(telemetryTransportQuicDatagram),
              "quic");
    EXPECT_EQ(schemeOfTelemetryTransport(actuationTransportQuicStream), "");
    EXPECT_EQ(schemeOfTelemetryTransport("bogus"), "");

    EXPECT_EQ(schemeOfActuationTransport(actuationTransportTcp), "tcp");
    EXPECT_EQ(schemeOfActuationTransport(actuationTransportQuicStream), "quic");
    EXPECT_EQ(schemeOfActuationTransport(telemetryTransportQuicStream), "");
    EXPECT_EQ(schemeOfActuationTransport("bogus"), "");

    EXPECT_EQ(schemeOfIngressProtocol(ingressProtocolUdp), "udp");
    EXPECT_EQ(schemeOfIngressProtocol(ingressProtocolTcp), "tcp");
    EXPECT_EQ(schemeOfIngressProtocol(telemetryTransportUdp), "");

    // tcp:// is not a telemetry endpoint
    EXPECT_FALSE(parseEndpoint("tcp://10.0.0.1:9091", telemetrySchemes));

    // the scheme decides the Transport written: udp -> UDP, quic ->
    // QUICStream on the telemetry object; tcp -> TCP, quic -> QUICStream
    // on the actuation object, udp has no actuation transport
    EXPECT_EQ(telemetryTransportForScheme("udp"), telemetryTransportUdp);
    EXPECT_EQ(telemetryTransportForScheme("quic"),
              telemetryTransportQuicStream);
    EXPECT_EQ(actuationTransportForScheme("tcp"), actuationTransportTcp);
    EXPECT_EQ(actuationTransportForScheme("quic"),
              actuationTransportQuicStream);
    EXPECT_EQ(actuationTransportForScheme("udp"), "");
}

TEST(NvidiaNstRender, ComposesUrisFromTypedSettings)
{
    Settings s;
    s.telemetry.enabled = true;
    s.telemetry.address = "192.0.2.10";
    s.telemetry.port = 9095;
    s.telemetry.transport = telemetryTransportQuicDatagram;
    s.actuation.enabled = true;
    nlohmann::json json;
    renderSettings(json, "HGX_BMC_0", s);
    EXPECT_EQ(json["@odata.type"], "#NvidiaNST.v1_1_0.NvidiaNST");
    if constexpr (BMCWEB_NVIDIA_NST_CLIENT_CERTIFICATES)
    {
        EXPECT_EQ(
            json["ClientCertificates"]["@odata.id"],
            "/redfish/v1/Managers/HGX_BMC_0/Oem/Nvidia/NST/ClientCertificates");
    }
    else
    {
        EXPECT_FALSE(json.contains("ClientCertificates"));
    }
    EXPECT_EQ(json["@odata.id"],
              "/redfish/v1/Managers/HGX_BMC_0/Oem/Nvidia/NST");
    EXPECT_EQ(json["TelemetryEnabled"], true);
    EXPECT_EQ(json["TelemetryEndpoint"], "quic://192.0.2.10:9095");
    // specification properties only: the D-Bus Transport is not exposed
    EXPECT_FALSE(json.contains("TransportProfile"));
    EXPECT_EQ(json["ActuationEnabled"], true);
}

TEST(NvidiaNstRender, LinksTheManifestViews)
{
    for (const char* managerId : {"BMC_0", "HGX_BMC_0"})
    {
        nlohmann::json json;
        renderSettings(json, managerId, Settings{});
        const std::string base = std::string("/redfish/v1/Managers/") +
                                 managerId + "/Oem/Nvidia/NST";
        EXPECT_EQ(json["SensorManifest"]["@odata.id"],
                  base + "/SensorManifest");
        EXPECT_EQ(json["KnobManifest"]["@odata.id"], base + "/KnobManifest");
        EXPECT_EQ(json["SensorManifest"].size(), 1U);
        EXPECT_EQ(json["KnobManifest"].size(), 1U);
    }
}

// Without the telemetry settings object a Manager has no NST: the manifest
// views are 404 like the NST resource, and no device lookup is made
TEST(NvidiaNstManifestGet, NoSettingsObjectIsNotFound)
{
    for (nvidia_nst_manifest::Kind kind :
         {nvidia_nst_manifest::Kind::Sensor, nvidia_nst_manifest::Kind::Knob})
    {
        auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
        afterManifestNstLookup(
            kind, asyncResp, "BMC_0",
            boost::system::error_code(EBADR, boost::system::generic_category()),
            dbus::utility::MapperGetObject{});
        EXPECT_EQ(asyncResp->res.result(),
                  boost::beast::http::status::not_found);
        EXPECT_FALSE(asyncResp->res.jsonValue.contains("@odata.id"));
    }
}

TEST(NvidiaNstManifestGet, EmptyLookupIsNotFound)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    afterManifestNstLookup(nvidia_nst_manifest::Kind::Sensor, asyncResp,
                           "BMC_0", boost::system::error_code{},
                           dbus::utility::MapperGetObject{});
    EXPECT_EQ(asyncResp->res.result(), boost::beast::http::status::not_found);
}

TEST(NvidiaNstManifestGet, LookupFailureIsInternalError)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    afterManifestNstLookup(
        nvidia_nst_manifest::Kind::Knob, asyncResp, "BMC_0",
        boost::system::error_code(EIO, boost::system::generic_category()),
        dbus::utility::MapperGetObject{});
    EXPECT_EQ(asyncResp->res.result(),
              boost::beast::http::status::internal_server_error);
}

TEST(NvidiaNstRender, DefaultsRenderEmptyEndpoint)
{
    Settings s; // D-Bus defaults: off, no address, port 9091, UDP / TCP
    nlohmann::json json;
    renderSettings(json, "bmc", s);
    EXPECT_EQ(json["TelemetryEnabled"], false);
    EXPECT_EQ(json["TelemetryEndpoint"], "");
    EXPECT_EQ(json["ActuationEnabled"], false);
    // no ingress object: producer shape, actuation destination empty too
    EXPECT_EQ(json["ActuationEndpoint"], "");
    EXPECT_FALSE(json.contains("Ingress"));
}

TEST(NvidiaNstRender, UnknownTransportFallsBackToTheChannelDefault)
{
    // a value this build does not know is logged and read as the channel's
    // default scheme: udp for telemetry, tcp for a producer's actuation,
    // quic for a gateway's; the GET never fails on it
    Settings s;
    s.telemetry.address = "10.0.0.9";
    s.telemetry.transport = "com.nvidia.Telemetry.Nst.Telemetry.Transport.X";
    s.actuation.address = "10.0.0.9";
    s.actuation.transport = "com.nvidia.Telemetry.Nst.Actuation.Transport.X";
    nlohmann::json json;
    renderSettings(json, "bmc", s);
    EXPECT_EQ(json["TelemetryEndpoint"], "udp://10.0.0.9:9091");
    EXPECT_EQ(json["ActuationEndpoint"], "tcp://10.0.0.9:9091");

    s.ingress = Ingress{};
    nlohmann::json json2;
    renderSettings(json2, "bmc", s);
    EXPECT_EQ(json2["ActuationEndpoint"], "quic://10.0.0.9:9091");

    EXPECT_EQ(schemeOrDefault("", schemeQuic, "Actuation.Transport", "X"),
              "quic");
    EXPECT_EQ(schemeOrDefault("tcp", schemeQuic, "Actuation.Transport", "X"),
              "tcp");
}

void expectNotFound(const crow::Response& res)
{
    EXPECT_EQ(res.result(), boost::beast::http::status::not_found);
    const nlohmann::json& info =
        res.jsonValue["error"]["@Message.ExtendedInfo"][0];
    EXPECT_EQ(info["MessageId"], "Base.1.19.ResourceNotFound");
    EXPECT_EQ(info["MessageArgs"][0], "NvidiaNST");
    EXPECT_EQ(info["MessageArgs"][1], "NST");
}

TEST(NvidiaNstGetAllError, AbsentObjectInterfaceOrServiceIs404)
{
    // sd-bus: UnknownObject and UnknownInterface arrive as EBADR,
    // ServiceUnknown as EHOSTUNREACH, an error name outside its map as EIO
    const std::array<int, 3> codes{EBADR, EHOSTUNREACH, EIO};
    for (int code : codes)
    {
        crow::Response res;
        handleGetAllError(res, boost::system::error_code(
                                   code, boost::system::generic_category()));
        expectNotFound(res);
    }
}

TEST(NvidiaNstGetAllError, OtherFailuresAre500)
{
    const std::array<int, 3> codes{ETIMEDOUT, EACCES, EINVAL};
    for (int code : codes)
    {
        crow::Response res;
        handleGetAllError(res, boost::system::error_code(
                                   code, boost::system::generic_category()));
        EXPECT_EQ(res.result(),
                  boost::beast::http::status::internal_server_error);
    }
}

// The D-Bus property of each write, in order; a write on the actuation
// object is shown as Actuation.<property>, one on the telemetry object by
// its name. Path and interface must pair up.
std::vector<std::string> dbusOrder(const std::vector<Write>& writes)
{
    std::vector<std::string> order;
    order.reserve(writes.size());
    for (const Write& w : writes)
    {
        if (w.dbusPath == actuationPath)
        {
            EXPECT_EQ(w.dbusInterface, actuationIface);
            order.push_back("Actuation." + w.dbusProperty);
        }
        else
        {
            EXPECT_EQ(w.dbusPath, telemetryPath);
            EXPECT_EQ(w.dbusInterface, telemetryIface);
            order.push_back(w.dbusProperty);
        }
    }
    return order;
}

TEST(NvidiaNstPlan, EnableWritesDestinationBeforeEnabled)
{
    Settings current; // producer Manager (no ingress object)
    PatchRequest req;
    req.telemetryEnabled = true;
    req.telemetryEndpoint =
        parseEndpoint("quic://10.0.0.9:9095", telemetrySchemes);
    crow::Response res;
    std::vector<Write> writes;
    ASSERT_TRUE(planWrites(res, req, current, writes));
    // Endpoint and switch in one PATCH with both switches off;
    // destination first (the producer's actuation object follows it), the
    // switch last, so it is never seen on behind a half-written destination
    EXPECT_EQ(dbusOrder(writes),
              (std::vector<std::string>{"Transport", "Port", "Address",
                                        "Actuation.Port", "Actuation.Address",
                                        "Enabled"}));
    EXPECT_EQ(std::get<std::string>(writes[0].value),
              telemetryTransportQuicStream);
    EXPECT_EQ(std::get<uint16_t>(writes[1].value), 9095);
    EXPECT_EQ(std::get<std::string>(writes[2].value), "10.0.0.9");
    EXPECT_EQ(std::get<uint16_t>(writes[3].value), 9095);
    EXPECT_EQ(std::get<std::string>(writes[4].value), "10.0.0.9");
    EXPECT_EQ(std::get<bool>(writes[5].value), true);
}

void expectConflict(const crow::Response& res, const std::string& first,
                    const std::string& second)
{
    EXPECT_EQ(res.result(), boost::beast::http::status::bad_request);
    const nlohmann::json& info =
        res.jsonValue["error"]["@Message.ExtendedInfo"][0];
    EXPECT_EQ(info["MessageId"], "Base.1.19.PropertyValueConflict");
    EXPECT_EQ(info["MessageArgs"][0], first);
    EXPECT_EQ(info["MessageArgs"][1], second);
}

TEST(NvidiaNstPlan, DestinationChangeWhileStreamingIsRefused)
{
    // The destination is locked while TelemetryEnabled is on; 400
    // PropertyValueConflict naming the switch, nothing written
    Settings current;
    current.telemetry.enabled = true;
    current.telemetry.address = "10.0.0.1";
    PatchRequest req; // no TelemetryEnabled in the request
    req.telemetryEndpoint =
        parseEndpoint("quic://10.0.0.2:9095", telemetrySchemes);
    crow::Response res;
    std::vector<Write> writes;
    EXPECT_FALSE(planWrites(res, req, current, writes));
    expectConflict(res, "TelemetryEndpoint", "TelemetryEnabled");
    EXPECT_TRUE(writes.empty());

    // turning the switch off in the same PATCH does not unlock it: the
    // operator flow is switches off, endpoint, switches on, one PATCH each
    req.telemetryEnabled = false;
    crow::Response res2;
    EXPECT_FALSE(planWrites(res2, req, current, writes));
    expectConflict(res2, "TelemetryEndpoint", "TelemetryEnabled");
    EXPECT_TRUE(writes.empty());

    // the same destination value is still a destination write
    PatchRequest same;
    same.telemetryEndpoint =
        parseEndpoint("udp://10.0.0.1:9091", telemetrySchemes);
    crow::Response res3;
    EXPECT_FALSE(planWrites(res3, same, current, writes));
    expectConflict(res3, "TelemetryEndpoint", "TelemetryEnabled");
    EXPECT_TRUE(writes.empty());
}

TEST(NvidiaNstReply, StoredIsOkWithoutABody)
{
    // An accepted PATCH answers 200 and carries no body: the code means
    // stored, the applied state is read with a GET (Status). Whatever the
    // handler had put into the JSON before is dropped.
    crow::Response res;
    res.jsonValue["TelemetryEnabled"] = true;
    replyStored(res);
    EXPECT_EQ(res.result(), boost::beast::http::status::ok);
    EXPECT_TRUE(res.jsonValue.empty());
}

TEST(NvidiaNstPlan, EndpointLockedWhileASwitchIsOnWritesNothing)
{
    // TelemetryEndpoint while ActuationEnabled is on, with TelemetryEnabled
    // off: 400 PropertyValueConflict naming ActuationEnabled, no write
    Settings current;
    current.actuation.enabled = true;
    current.telemetry.address = "172.31.13.241";
    PatchRequest req;
    req.telemetryEndpoint =
        parseEndpoint("udp://172.31.13.242:9091", telemetrySchemes);
    crow::Response res;
    std::vector<Write> writes;
    EXPECT_FALSE(planWrites(res, req, current, writes));
    expectConflict(res, "TelemetryEndpoint", "ActuationEnabled");
    EXPECT_TRUE(writes.empty());
    // clearing the destination is a destination change too
    PatchRequest clear;
    clear.clearTelemetryEndpoint = true;
    crow::Response res2;
    EXPECT_FALSE(planWrites(res2, clear, current, writes));
    expectConflict(res2, "TelemetryEndpoint", "ActuationEnabled");
    EXPECT_TRUE(writes.empty());
}

TEST(NvidiaNstPlan, DestinationChangeWhileActuationOnIsRefused)
{
    // ActuationEnabled alone locks the destination too (the producer's
    // actuation channel goes to the telemetry destination); the message
    // names it
    Settings current;
    current.actuation.enabled = true;
    current.telemetry.address = "10.0.0.1";
    PatchRequest req;
    req.telemetryEndpoint =
        parseEndpoint("quic://10.0.0.2:9095", telemetrySchemes);
    crow::Response res;
    std::vector<Write> writes;
    EXPECT_FALSE(planWrites(res, req, current, writes));
    expectConflict(res, "TelemetryEndpoint", "ActuationEnabled");
    EXPECT_TRUE(writes.empty());

    // clearing the destination is a destination change as well
    PatchRequest clear;
    clear.clearTelemetryEndpoint = true;
    crow::Response res2;
    EXPECT_FALSE(planWrites(res2, clear, current, writes));
    expectConflict(res2, "TelemetryEndpoint", "ActuationEnabled");
    EXPECT_TRUE(writes.empty());

    // with both switches on, TelemetryEnabled is the switch named
    current.telemetry.enabled = true;
    crow::Response res3;
    EXPECT_FALSE(planWrites(res3, req, current, writes));
    expectConflict(res3, "TelemetryEndpoint", "TelemetryEnabled");
    EXPECT_TRUE(writes.empty());

    // the switches alone are not locked: actuation off is written on the
    // actuation object
    PatchRequest off;
    off.actuationEnabled = false;
    crow::Response res4;
    ASSERT_TRUE(planWrites(res4, off, current, writes));
    EXPECT_EQ(dbusOrder(writes),
              (std::vector<std::string>{"Actuation.Enabled"}));
    EXPECT_EQ(std::get<bool>(writes[0].value), false);
}

TEST(NvidiaNstPlan, DestinationChangeWhileDisabledIsStored)
{
    // Both switches off, the endpoint alone is stored and the switches stay
    // as they are; on a producer the actuation object follows
    Settings current;
    PatchRequest req;
    req.telemetryEndpoint =
        parseEndpoint("udp://10.0.0.2:9091", telemetrySchemes);
    crow::Response res;
    std::vector<Write> writes;
    ASSERT_TRUE(planWrites(res, req, current, writes));
    EXPECT_EQ(
        dbusOrder(writes),
        (std::vector<std::string>{"Transport", "Port", "Address",
                                  "Actuation.Port", "Actuation.Address"}));
}

TEST(NvidiaNstPlan, DisableAndClearAreSeparatePatches)
{
    // Disable and clear in one PATCH while streaming is refused (the
    // destination is locked until the switch is off); disable alone, then
    // clear with both switches off, each succeed
    Settings current;
    current.telemetry.enabled = true;
    current.telemetry.address = "10.0.0.9";
    current.actuation.address = "10.0.0.9";
    PatchRequest req;
    req.telemetryEnabled = false;
    req.clearTelemetryEndpoint = true;
    crow::Response res;
    std::vector<Write> writes;
    EXPECT_FALSE(planWrites(res, req, current, writes));
    expectConflict(res, "TelemetryEndpoint", "TelemetryEnabled");
    EXPECT_TRUE(writes.empty());

    PatchRequest disable;
    disable.telemetryEnabled = false;
    crow::Response res2;
    ASSERT_TRUE(planWrites(res2, disable, current, writes));
    EXPECT_EQ(dbusOrder(writes), (std::vector<std::string>{"Enabled"}));
    EXPECT_EQ(std::get<bool>(writes[0].value), false);

    // the clear empties both the telemetry and the producer's actuation
    // destination
    current.telemetry.enabled = false;
    PatchRequest clear;
    clear.clearTelemetryEndpoint = true;
    writes.clear();
    crow::Response res3;
    ASSERT_TRUE(planWrites(res3, clear, current, writes));
    EXPECT_EQ(dbusOrder(writes),
              (std::vector<std::string>{"Address", "Actuation.Address"}));
    EXPECT_EQ(std::get<std::string>(writes[0].value), "");
    EXPECT_EQ(std::get<std::string>(writes[1].value), "");
}

TEST(NvidiaNstPlan, EnableWithoutDestinationIsRejected)
{
    Settings current; // no address
    PatchRequest req;
    req.telemetryEnabled = true;
    crow::Response res;
    std::vector<Write> writes;
    EXPECT_FALSE(planWrites(res, req, current, writes));
    expectConflict(res, "TelemetryEnabled", "TelemetryEndpoint");
    EXPECT_TRUE(writes.empty());

    // enable and clear in one PATCH with both switches off: the switch
    // would come on with no destination
    req.clearTelemetryEndpoint = true;
    crow::Response res2;
    EXPECT_FALSE(planWrites(res2, req, current, writes));
    expectConflict(res2, "TelemetryEnabled", "TelemetryEndpoint");
    EXPECT_TRUE(writes.empty());

    // clearing the destination while streaming is enabled is the endpoint lock,
    // naming the destination and the switch that is on
    current.telemetry.enabled = true;
    current.telemetry.address = "10.0.0.9";
    PatchRequest clear;
    clear.clearTelemetryEndpoint = true;
    crow::Response res3;
    EXPECT_FALSE(planWrites(res3, clear, current, writes));
    expectConflict(res3, "TelemetryEndpoint", "TelemetryEnabled");
    EXPECT_TRUE(writes.empty());
}

TEST(NvidiaNstPlan, EnableWithExistingDestinationWritesOnlyEnabled)
{
    Settings current;
    current.telemetry.address = "10.0.0.9";
    PatchRequest req;
    req.telemetryEnabled = true;
    crow::Response res;
    std::vector<Write> writes;
    ASSERT_TRUE(planWrites(res, req, current, writes));
    EXPECT_EQ(dbusOrder(writes), (std::vector<std::string>{"Enabled"}));
    EXPECT_EQ(std::get<bool>(writes[0].value), true);
}

TEST(NvidiaNstPlan, QuicEndpointSelectsTheStreamProfile)
{
    // QUICDatagram can be set on D-Bus directly; a quic:// endpoint written
    // through Redfish selects QUICStream, the only QUIC profile the Redfish
    // surface can express (specification properties only).
    Settings current;
    current.telemetry.address = "10.0.0.9";
    current.telemetry.port = 9095;
    current.telemetry.transport = telemetryTransportQuicDatagram;
    PatchRequest req;
    req.telemetryEndpoint =
        parseEndpoint("quic://10.0.0.10:9095", telemetrySchemes);
    crow::Response res;
    std::vector<Write> writes;
    ASSERT_TRUE(planWrites(res, req, current, writes));
    EXPECT_EQ(
        dbusOrder(writes),
        (std::vector<std::string>{"Transport", "Port", "Address",
                                  "Actuation.Port", "Actuation.Address"}));
    EXPECT_EQ(std::get<std::string>(writes[0].value),
              telemetryTransportQuicStream);
    EXPECT_EQ(writes[0].redfishProperty, "TelemetryEndpoint");
}

TEST(NvidiaNstPlan, AllowedTransportsRejectsASchemeOutsideThePolicy)
{
    // The BMC telemetry object allows QUICStream only; a udp:// endpoint
    // selects UDP, which is not in the list: 400, nothing written
    Settings current;
    current.telemetry.allowedTransports = {
        std::string(telemetryTransportQuicStream)};
    PatchRequest req;
    req.telemetryEndpoint =
        parseEndpoint("udp://10.0.0.9:9091", telemetrySchemes);
    crow::Response res;
    std::vector<Write> writes;
    EXPECT_FALSE(planWrites(res, req, current, writes));
    EXPECT_EQ(res.result(), boost::beast::http::status::bad_request);
    // a property-level message: annotated on the property, not in "error"
    const nlohmann::json& list =
        res.jsonValue["TelemetryEndpoint@Message.ExtendedInfo"];
    ASSERT_TRUE(list.is_array());
    ASSERT_EQ(list.size(), 1U);
    EXPECT_EQ(list[0]["MessageId"], "Base.1.19.PropertyValueNotInList");
    EXPECT_EQ(list[0]["MessageArgs"][0], "udp");
    EXPECT_EQ(list[0]["MessageArgs"][1], "TelemetryEndpoint");
    EXPECT_TRUE(writes.empty());

    // the same request with TelemetryEnabled true is refused the same way,
    // before the destination-or-enable check and before any write
    req.telemetryEnabled = true;
    crow::Response res2;
    EXPECT_FALSE(planWrites(res2, req, current, writes));
    EXPECT_EQ(res2.result(), boost::beast::http::status::bad_request);
    EXPECT_EQ(res2.jsonValue["TelemetryEndpoint@Message.ExtendedInfo"][0]
                            ["MessageId"],
              "Base.1.19.PropertyValueNotInList");
    EXPECT_FALSE(res2.jsonValue.contains("error"));
    EXPECT_TRUE(writes.empty());
}

TEST(NvidiaNstPlan, AllowedTransportsAcceptsASchemeInThePolicy)
{
    // quic:// selects QUICStream, which the BMC policy allows
    Settings current;
    current.telemetry.allowedTransports = {
        std::string(telemetryTransportQuicStream)};
    PatchRequest req;
    req.telemetryEndpoint =
        parseEndpoint("quic://10.0.0.9:9095", telemetrySchemes);
    crow::Response res;
    std::vector<Write> writes;
    ASSERT_TRUE(planWrites(res, req, current, writes));
    EXPECT_EQ(
        dbusOrder(writes),
        (std::vector<std::string>{"Transport", "Port", "Address",
                                  "Actuation.Port", "Actuation.Address"}));
    EXPECT_EQ(std::get<std::string>(writes[0].value),
              telemetryTransportQuicStream);

    // udp:// on the HMC policy (UDP only)
    Settings hmc;
    hmc.telemetry.allowedTransports = {std::string(telemetryTransportUdp)};
    PatchRequest udp;
    udp.telemetryEndpoint =
        parseEndpoint("udp://10.0.0.9:9091", telemetrySchemes);
    writes.clear();
    ASSERT_TRUE(planWrites(res, udp, hmc, writes));
    EXPECT_EQ(std::get<std::string>(writes[0].value), telemetryTransportUdp);

    // a policy that lists both profiles of QUIC still admits quic://
    Settings both;
    both.telemetry.allowedTransports = {
        std::string(telemetryTransportQuicDatagram),
        std::string(telemetryTransportQuicStream)};
    writes.clear();
    ASSERT_TRUE(planWrites(res, req, both, writes));
}

TEST(NvidiaNstPlan, AllowedTransportsAbsentOrEmptyMeansNoRestriction)
{
    // an older settings object without the property, or one with an empty
    // list: every specification scheme is accepted
    PatchRequest udp;
    udp.telemetryEndpoint =
        parseEndpoint("udp://10.0.0.9:9091", telemetrySchemes);
    PatchRequest quic;
    quic.telemetryEndpoint =
        parseEndpoint("quic://10.0.0.9:9095", telemetrySchemes);
    crow::Response res;
    std::vector<Write> writes;

    Settings absent; // allowedTransports is nullopt
    ASSERT_TRUE(planWrites(res, udp, absent, writes));
    writes.clear();
    ASSERT_TRUE(planWrites(res, quic, absent, writes));

    Settings empty;
    empty.telemetry.allowedTransports = std::vector<std::string>{};
    writes.clear();
    ASSERT_TRUE(planWrites(res, udp, empty, writes));
    writes.clear();
    ASSERT_TRUE(planWrites(res, quic, empty, writes));

    // the policy is not consulted when the destination is not written:
    // enabling, disabling or clearing never fails on AllowedTransports
    Settings strict;
    strict.telemetry.allowedTransports = {
        std::string(telemetryTransportQuicStream)};
    strict.telemetry.address = "10.0.0.9"; // current Transport UDP, outside
    PatchRequest enable;
    enable.telemetryEnabled = true;
    writes.clear();
    ASSERT_TRUE(planWrites(res, enable, strict, writes));
    PatchRequest clear;
    clear.clearTelemetryEndpoint = true;
    writes.clear();
    ASSERT_TRUE(planWrites(res, clear, strict, writes));
}

TEST(NvidiaNstPatch, TransportProfileIsAnUnknownProperty)
{
    // handleNstPatch reads the specification properties with
    // json_util::readJsonPatch, which rejects anything else as
    // PropertyUnknown; TransportProfile is not a property of this resource.
    crow::Response res;
    std::error_code ec;
    crow::Request req(
        R"({"TelemetryEnabled": true, "TransportProfile": "UDP"})", ec);
    req.addHeader(boost::beast::http::field::content_type, "application/json");
    std::optional<bool> telemetryEnabled;
    std::optional<std::string> telemetryEndpoint;
    std::optional<bool> actuationEnabled;
    EXPECT_FALSE(json_util::readJsonPatch(
        req, res, "TelemetryEnabled", telemetryEnabled, "TelemetryEndpoint",
        telemetryEndpoint, "ActuationEnabled", actuationEnabled));
    EXPECT_EQ(res.result(), boost::beast::http::status::bad_request);
    EXPECT_NE(res.jsonValue.dump().find("PropertyUnknown"), std::string::npos);
}

TEST(NvidiaNstPlan, ActuationEnabledIsWrittenOnTheActuationObject)
{
    // on a producer the actuation channel uses the telemetry destination;
    // enabling it writes Enabled on the actuation object alone, regardless
    // of the current destination
    Settings current;
    PatchRequest req;
    req.actuationEnabled = true;
    crow::Response res;
    std::vector<Write> writes;
    ASSERT_TRUE(planWrites(res, req, current, writes));
    EXPECT_EQ(dbusOrder(writes),
              (std::vector<std::string>{"Actuation.Enabled"}));
    EXPECT_EQ(std::get<bool>(writes[0].value), true);
    EXPECT_EQ(writes[0].redfishProperty, "ActuationEnabled");

    Settings on;
    on.actuation.enabled = true;
    PatchRequest off;
    off.actuationEnabled = false;
    writes.clear();
    ASSERT_TRUE(planWrites(res, off, on, writes));
    EXPECT_EQ(dbusOrder(writes),
              (std::vector<std::string>{"Actuation.Enabled"}));
    EXPECT_EQ(std::get<bool>(writes[0].value), false);

    // requested values are written even when unchanged
    writes.clear();
    ASSERT_TRUE(planWrites(res, req, on, writes));
    EXPECT_EQ(dbusOrder(writes),
              (std::vector<std::string>{"Actuation.Enabled"}));
}

TEST(NvidiaNstPlan, EndpointAndBothSwitchesInOnePatchWithBothOff)
{
    // Allowed while both switches are off; the destination fields first,
    // then actuation Enabled, then telemetry Enabled
    Settings current;
    PatchRequest req;
    req.telemetryEnabled = true;
    req.actuationEnabled = true;
    req.telemetryEndpoint =
        parseEndpoint("quic://10.0.0.9:9095", telemetrySchemes);
    crow::Response res;
    std::vector<Write> writes;
    ASSERT_TRUE(planWrites(res, req, current, writes));
    EXPECT_EQ(dbusOrder(writes),
              (std::vector<std::string>{"Transport", "Port", "Address",
                                        "Actuation.Port", "Actuation.Address",
                                        "Actuation.Enabled", "Enabled"}));
    EXPECT_EQ(std::get<bool>(writes[5].value), true);
    EXPECT_EQ(std::get<bool>(writes[6].value), true);

    // the same PATCH with both switches on is refused as a whole, even
    // though it turns them off: it carries an endpoint, nothing is written
    Settings on;
    on.telemetry.enabled = true;
    on.telemetry.address = "10.0.0.9";
    on.actuation.enabled = true;
    PatchRequest off;
    off.telemetryEnabled = false;
    off.actuationEnabled = false;
    off.clearTelemetryEndpoint = true;
    writes.clear();
    crow::Response res2;
    EXPECT_FALSE(planWrites(res2, off, on, writes));
    expectConflict(res2, "TelemetryEndpoint", "TelemetryEnabled");
    EXPECT_TRUE(writes.empty());

    // both switches off without a destination: written in the fixed order
    PatchRequest switches;
    switches.telemetryEnabled = false;
    switches.actuationEnabled = false;
    crow::Response res3;
    ASSERT_TRUE(planWrites(res3, switches, on, writes));
    EXPECT_EQ(dbusOrder(writes),
              (std::vector<std::string>{"Actuation.Enabled", "Enabled"}));
    EXPECT_EQ(std::get<bool>(writes[0].value), false);
    EXPECT_EQ(std::get<bool>(writes[1].value), false);
}

TEST(NvidiaNstPlan, RequestedValuesAreWrittenEvenWhenUnchanged)
{
    // the plan must not depend on the GetAll snapshot staying current
    Settings current;
    current.telemetry.address = "10.0.0.9";
    current.actuation.address = "10.0.0.9";
    PatchRequest req;
    req.telemetryEndpoint =
        parseEndpoint("udp://10.0.0.9:9091", telemetrySchemes);
    req.telemetryEnabled = false;
    crow::Response res;
    std::vector<Write> writes;
    ASSERT_TRUE(planWrites(res, req, current, writes));
    EXPECT_EQ(dbusOrder(writes),
              (std::vector<std::string>{"Transport", "Port", "Address",
                                        "Actuation.Port", "Actuation.Address",
                                        "Enabled"}));
    EXPECT_EQ(std::get<bool>(writes[5].value), false);
}

// A gateway Manager (BMC): the ingress object is present; telemetry stored
// as quic://10.0.0.9:9095, actuation object QUICStream with no destination
// yet; both policies QUIC only
Settings gatewaySettings()
{
    Settings s;
    s.telemetry.address = "10.0.0.9";
    s.telemetry.port = 9095;
    s.telemetry.transport = telemetryTransportQuicStream;
    s.telemetry.allowedTransports = {
        std::string(telemetryTransportQuicStream),
        std::string(telemetryTransportQuicDatagram)};
    s.actuation.port = defaultPortQuic;
    s.actuation.transport = actuationTransportQuicStream;
    s.actuation.allowedTransports = {std::string(actuationTransportQuicStream)};
    s.ingress = Ingress{};
    s.ingress->address = "172.31.13.241";
    s.ingress->port = 9091;
    return s;
}

// A producer Manager (HMC): no ingress object; telemetry udp to the gateway
// ingress, actuation TCP to the same host and port
Settings producerSettings()
{
    Settings s;
    s.telemetry.address = "172.31.13.241";
    s.telemetry.port = 9091;
    s.telemetry.allowedTransports = {std::string(telemetryTransportUdp)};
    s.actuation.address = "172.31.13.241";
    s.actuation.port = 9091;
    s.actuation.transport = actuationTransportTcp;
    s.actuation.allowedTransports = {std::string(actuationTransportTcp)};
    return s;
}

// A property-level message: annotated on the property, not in "error".
// PropertyNotWritable carries the code the message registry gives it, 405.
void expectPropertyMessage(const crow::Response& res,
                           const std::string& property,
                           const std::string& messageId,
                           const std::string& firstArg)
{
    EXPECT_EQ(res.result(), messageId == "PropertyNotWritable"
                                ? boost::beast::http::status::method_not_allowed
                                : boost::beast::http::status::bad_request);
    EXPECT_FALSE(res.jsonValue.contains("error"));
    const nlohmann::json& list =
        res.jsonValue[property + "@Message.ExtendedInfo"];
    ASSERT_TRUE(list.is_array());
    ASSERT_EQ(list.size(), 1U);
    EXPECT_EQ(list[0]["MessageId"], "Base.1.19." + messageId);
    EXPECT_EQ(list[0]["MessageArgs"][0], firstArg);
}

TEST(NvidiaNstShape, FollowsTheIngressObject)
{
    // the shape is read from the ingress object alone, not from a build
    // flag, the Manager id or the egress policies: absent is a producer
    // Manager (ActuationEndpoint read-only, no Ingress), present is a
    // gateway Manager (ActuationEndpoint writable, Ingress rendered)
    Settings s = producerSettings();
    s.telemetry.allowedTransports = {
        std::string(telemetryTransportQuicStream)}; // irrelevant
    EXPECT_FALSE(s.gateway());
    nlohmann::json json;
    renderSettings(json, "BMC_0", s);
    EXPECT_EQ(json["ActuationEndpoint"], "tcp://172.31.13.241:9091");
    EXPECT_FALSE(json.contains("Ingress"));
    PatchRequest req;
    req.actuationEndpoint = "quic://172.31.13.241:9091";
    crow::Response res;
    std::vector<Write> writes;
    EXPECT_FALSE(planWrites(res, req, s, writes));
    expectPropertyMessage(res, "ActuationEndpoint", "PropertyNotWritable",
                          "ActuationEndpoint");

    // the ingress object makes it a gateway: Ingress rendered, the
    // actuation object writable under its own policy
    s.ingress = Ingress{};
    s.ingress->address = "172.31.13.241";
    s.actuation.allowedTransports.reset();
    s.telemetry.address = "172.31.13.241";
    s.telemetry.port = 9091;
    EXPECT_TRUE(s.gateway());
    nlohmann::json json2;
    renderSettings(json2, "BMC_0", s);
    EXPECT_EQ(json2["ActuationEndpoint"], "tcp://172.31.13.241:9091");
    EXPECT_EQ(json2["Ingress"]["Telemetry"], "udp://172.31.13.241:9091");
    crow::Response res2;
    ASSERT_TRUE(planWrites(res2, req, s, writes));
    EXPECT_EQ(dbusOrder(writes),
              (std::vector<std::string>{"Actuation.Transport", "Actuation.Port",
                                        "Actuation.Address"}));
    EXPECT_EQ(std::get<std::string>(writes[0].value),
              actuationTransportQuicStream);
}

TEST(NvidiaNstRender, GatewayComposesActuationEndpointAndIngress)
{
    Settings s = gatewaySettings();
    s.actuation.address = "10.0.0.9";
    s.actuation.port = 9095;
    nlohmann::json json;
    renderSettings(json, "BMC_0", s);
    EXPECT_EQ(json["Name"],
              "NST streaming telemetry and actuation configuration");
    EXPECT_EQ(json["TelemetryEndpoint"], "quic://10.0.0.9:9095");
    EXPECT_EQ(json["ActuationEndpoint"], "quic://10.0.0.9:9095");
    ASSERT_TRUE(json.contains("Ingress"));
    EXPECT_EQ(json["Ingress"]["Telemetry"], "udp://172.31.13.241:9091");
    EXPECT_EQ(json["Ingress"]["Actuation"], "tcp://172.31.13.241:9091");
    EXPECT_EQ(json["Ingress"].size(), 2U);

    // an IPv6 ingress is bracketed like every other composed endpoint
    ASSERT_TRUE(s.ingress.has_value());
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
    s.ingress->address = "fd00::1";
    nlohmann::json json6;
    renderSettings(json6, "BMC_0", s);
    EXPECT_EQ(json6["Ingress"]["Telemetry"], "udp://[fd00::1]:9091");
    EXPECT_EQ(json6["Ingress"]["Actuation"], "tcp://[fd00::1]:9091");
}

TEST(NvidiaNstRender, GatewayWithoutActuationDestinationRendersEmpty)
{
    // "" when no actuation destination is stored (Address ""), Ingress is
    // still there
    Settings s = gatewaySettings();
    EXPECT_EQ(s.actuation.address, "");
    EXPECT_EQ(s.actuation.port, defaultPortQuic);
    nlohmann::json json;
    renderSettings(json, "BMC_0", s);
    EXPECT_EQ(json["ActuationEndpoint"], "");
    EXPECT_TRUE(json.contains("Ingress"));
}

TEST(NvidiaNstRender, IngressSchemesFollowTheProtocolProperties)
{
    // Ingress.Telemetry and Ingress.Actuation take their schemes from the
    // read-only TelemetryProtocol and ActuationProtocol values of the
    // ingress object (defaults UDP and TCP); a value this build does not
    // know is logged and read as the default
    Settings s = gatewaySettings();
    ASSERT_TRUE(s.ingress.has_value());
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
    auto& ingress = *s.ingress;
    EXPECT_EQ(ingress.telemetryProtocol, ingressProtocolUdp);
    EXPECT_EQ(ingress.actuationProtocol, ingressProtocolTcp);
    nlohmann::json json;
    renderSettings(json, "BMC_0", s);
    EXPECT_EQ(json["Ingress"]["Telemetry"], "udp://172.31.13.241:9091");
    EXPECT_EQ(json["Ingress"]["Actuation"], "tcp://172.31.13.241:9091");

    // the properties decide, not the code: the other value is composed
    ingress.telemetryProtocol = ingressProtocolTcp;
    ingress.actuationProtocol = ingressProtocolUdp;
    nlohmann::json json2;
    renderSettings(json2, "BMC_0", s);
    EXPECT_EQ(json2["Ingress"]["Telemetry"], "tcp://172.31.13.241:9091");
    EXPECT_EQ(json2["Ingress"]["Actuation"], "udp://172.31.13.241:9091");

    ingress.telemetryProtocol = "com.nvidia.Telemetry.Nst.Ingress.Protocol.X";
    ingress.actuationProtocol = "com.nvidia.Telemetry.Nst.Ingress.Protocol.X";
    nlohmann::json json3;
    renderSettings(json3, "BMC_0", s);
    EXPECT_EQ(json3["Ingress"]["Telemetry"], "udp://172.31.13.241:9091");
    EXPECT_EQ(json3["Ingress"]["Actuation"], "tcp://172.31.13.241:9091");
}

TEST(NvidiaNstRender, ProducerRendersTheStoredActuationObject)
{
    // HMC: ActuationEndpoint is tcp:// straight from the stored actuation
    // object (not derived from the telemetry object), read-only; no Ingress
    Settings s = producerSettings();
    nlohmann::json json;
    renderSettings(json, "HGX_BMC_0", s);
    EXPECT_EQ(json["Name"],
              "NST streaming telemetry and actuation configuration");
    EXPECT_EQ(json["TelemetryEndpoint"], "udp://172.31.13.241:9091");
    EXPECT_EQ(json["ActuationEndpoint"], "tcp://172.31.13.241:9091");
    EXPECT_FALSE(json.contains("Ingress"));

    // the telemetry object alone does not move it: PATCH keeps the two in
    // step, GET shows what is stored
    s.telemetry.address = "172.31.13.242";
    s.telemetry.port = 10001;
    nlohmann::json json2;
    renderSettings(json2, "HGX_BMC_0", s);
    EXPECT_EQ(json2["TelemetryEndpoint"], "udp://172.31.13.242:10001");
    EXPECT_EQ(json2["ActuationEndpoint"], "tcp://172.31.13.241:9091");

    s.actuation.address = "172.31.13.242";
    s.actuation.port = 10001;
    nlohmann::json json3;
    renderSettings(json3, "HGX_BMC_0", s);
    EXPECT_EQ(json3["ActuationEndpoint"], "tcp://172.31.13.242:10001");

    s.actuation.address.clear();
    nlohmann::json json4;
    renderSettings(json4, "HGX_BMC_0", s);
    EXPECT_EQ(json4["ActuationEndpoint"], "");
}

TEST(NvidiaNstRender, UnpackReadsTheThreeObjects)
{
    // the three property sets are read by name
    dbus::utility::DBusPropertiesMap telemetry = {
        {"Enabled", false},
        {"Address", std::string("10.0.0.9")},
        {"Port", uint16_t{9095}},
        {"Transport", std::string(telemetryTransportQuicStream)},
        {"AllowedTransports",
         std::vector<std::string>{std::string(telemetryTransportQuicStream)}}};
    Settings s;
    ASSERT_TRUE(unpackTelemetry(telemetry, s.telemetry));
    EXPECT_EQ(s.telemetry.address, "10.0.0.9");
    EXPECT_EQ(s.telemetry.port, 9095);
    EXPECT_EQ(s.telemetry.transport, telemetryTransportQuicStream);
    ASSERT_TRUE(s.telemetry.allowedTransports);
    EXPECT_EQ(req(s.telemetry.allowedTransports).size(), 1U);
    EXPECT_FALSE(s.ingress);

    dbus::utility::DBusPropertiesMap actuation = {
        {"Enabled", true},
        {"Address", std::string("10.0.0.9")},
        {"Port", uint16_t{9095}},
        {"Transport", std::string(actuationTransportQuicStream)},
        {"AllowedTransports",
         std::vector<std::string>{std::string(actuationTransportQuicStream)}}};
    ASSERT_TRUE(unpackActuation(actuation, s.actuation));
    EXPECT_EQ(s.actuation.enabled, true);
    EXPECT_EQ(s.actuation.address, "10.0.0.9");
    EXPECT_EQ(s.actuation.port, 9095);
    EXPECT_EQ(s.actuation.transport, actuationTransportQuicStream);

    // an older actuation object without AllowedTransports still unpacks
    dbus::utility::DBusPropertiesMap older = {
        {"Enabled", false},
        {"Address", std::string("172.31.13.241")},
        {"Port", uint16_t{9091}},
        {"Transport", std::string(actuationTransportTcp)}};
    Actuation a;
    ASSERT_TRUE(unpackActuation(older, a));
    EXPECT_FALSE(a.allowedTransports);
    EXPECT_EQ(a.transport, actuationTransportTcp);

    dbus::utility::DBusPropertiesMap ingress = {
        {"Address", std::string("172.31.13.241")},
        {"Port", uint16_t{9091}},
        {"TelemetryProtocol", std::string(ingressProtocolUdp)},
        {"ActuationProtocol", std::string(ingressProtocolTcp)}};
    Ingress i;
    ASSERT_TRUE(unpackIngress(ingress, i));
    EXPECT_EQ(i.address, "172.31.13.241");
    EXPECT_EQ(i.port, 9091);
    EXPECT_EQ(i.telemetryProtocol, ingressProtocolUdp);
    EXPECT_EQ(i.actuationProtocol, ingressProtocolTcp);

    // a wrongly typed property does not unpack
    dbus::utility::DBusPropertiesMap bad = {{"Address", uint16_t{1}},
                                            {"Port", uint16_t{9095}}};
    Actuation b;
    EXPECT_FALSE(unpackActuation(bad, b));
}

TEST(NvidiaNstGetAllError, AbsentIngressObjectMeansProducer)
{
    // the ingress object may be missing (sd-bus EBADR): producer Manager,
    // not an error; anything else is a failure. A property set that does
    // not unpack is 500.
    EXPECT_TRUE(objectAbsent(
        boost::system::error_code(EBADR, boost::system::generic_category())));
    EXPECT_FALSE(objectAbsent(boost::system::error_code(
        ETIMEDOUT, boost::system::generic_category())));
    EXPECT_FALSE(objectAbsent(boost::system::error_code()));
    crow::Response res;
    handleGetAllError(res, unpackError());
    EXPECT_EQ(res.result(), boost::beast::http::status::internal_server_error);
}

TEST(NvidiaNstGetAllError, AbsentActuationObjectIs500)
{
    // every Manager has an actuation object; a GetAll failure on it, the
    // absent-object code included, is never 404 (the resource is there)
    // but 500 with a log
    const std::array<int, 3> codes{EBADR, EHOSTUNREACH, ETIMEDOUT};
    for (int code : codes)
    {
        crow::Response res;
        handleGetAllError(res, actuationObjectError(boost::system::error_code(
                                   code, boost::system::generic_category())));
        EXPECT_EQ(res.result(),
                  boost::beast::http::status::internal_server_error)
            << code;
        EXPECT_EQ(res.jsonValue.dump().find("ResourceNotFound"),
                  std::string::npos);
    }
}

TEST(NvidiaNstPlan, ActuationEndpointEqualToTelemetryIsStored)
{
    // Equal-only: the actuation destination must be the telemetry
    // destination (one shared QUIC connection); written on the actuation
    // object as Transport, Port, then Address
    Settings current = gatewaySettings(); // quic://10.0.0.9:9095 stored
    PatchRequest req;
    req.actuationEndpoint = "quic://10.0.0.9:9095";
    crow::Response res;
    std::vector<Write> writes;
    ASSERT_TRUE(planWrites(res, req, current, writes));
    EXPECT_EQ(dbusOrder(writes),
              (std::vector<std::string>{"Actuation.Transport", "Actuation.Port",
                                        "Actuation.Address"}));
    EXPECT_EQ(writes[0].dbusPath, actuationPath);
    EXPECT_EQ(writes[0].dbusInterface, actuationIface);
    EXPECT_EQ(std::get<std::string>(writes[0].value),
              actuationTransportQuicStream);
    EXPECT_EQ(std::get<uint16_t>(writes[1].value), 9095);
    EXPECT_EQ(std::get<std::string>(writes[2].value), "10.0.0.9");
    EXPECT_EQ(writes[0].redfishProperty, "ActuationEndpoint");

    // the omitted port is the specification default 9095: still equal
    PatchRequest noPort;
    noPort.actuationEndpoint = "quic://10.0.0.9";
    writes.clear();
    ASSERT_TRUE(planWrites(res, noPort, current, writes));
    EXPECT_EQ(std::get<uint16_t>(writes[1].value), 9095);

    // and the other way round: telemetry written without a port, actuation
    // with 9095, in one PATCH
    PatchRequest both;
    both.telemetryEndpoint =
        parseEndpoint("quic://10.0.0.10", telemetrySchemes);
    both.actuationEndpoint = "quic://10.0.0.10:9095";
    writes.clear();
    ASSERT_TRUE(planWrites(res, both, current, writes));
    EXPECT_EQ(dbusOrder(writes),
              (std::vector<std::string>{"Transport", "Port", "Address",
                                        "Actuation.Transport", "Actuation.Port",
                                        "Actuation.Address"}));
}

TEST(NvidiaNstPlan, ActuationEndpointDifferentHostOrPortIsRefused)
{
    // separate actuation connections are not supported in this release:
    // 400 PropertyValueConflict naming ActuationEndpoint and
    // TelemetryEndpoint, nothing written
    Settings current = gatewaySettings(); // quic://10.0.0.9:9095 stored
    std::vector<Write> writes;

    PatchRequest host;
    host.actuationEndpoint = "quic://10.0.0.10:9095";
    crow::Response res;
    EXPECT_FALSE(planWrites(res, host, current, writes));
    expectConflict(res, "ActuationEndpoint", "TelemetryEndpoint");
    EXPECT_TRUE(writes.empty());

    PatchRequest port;
    port.actuationEndpoint = "quic://10.0.0.9:9096";
    crow::Response res2;
    EXPECT_FALSE(planWrites(res2, port, current, writes));
    expectConflict(res2, "ActuationEndpoint", "TelemetryEndpoint");
    EXPECT_TRUE(writes.empty());

    // both endpoints in one PATCH that differ from each other
    PatchRequest both;
    both.telemetryEndpoint =
        parseEndpoint("quic://10.0.0.10:9095", telemetrySchemes);
    both.actuationEndpoint = "quic://10.0.0.11:9095";
    crow::Response res3;
    EXPECT_FALSE(planWrites(res3, both, current, writes));
    expectConflict(res3, "ActuationEndpoint", "TelemetryEndpoint");
    EXPECT_TRUE(writes.empty());
}

TEST(NvidiaNstPlan, TelemetryWriteKeepsTheDestinationsEqual)
{
    // the two destinations are kept equal by the Redfish layer: a telemetry
    // destination change that would leave the stored actuation destination
    // different is refused; the same PATCH moving both is stored
    Settings current = gatewaySettings();
    current.actuation.address = "10.0.0.9";
    current.actuation.port = 9095;
    std::vector<Write> writes;

    PatchRequest telemetry;
    telemetry.telemetryEndpoint =
        parseEndpoint("quic://10.0.0.10:9095", telemetrySchemes);
    crow::Response res;
    EXPECT_FALSE(planWrites(res, telemetry, current, writes));
    expectConflict(res, "ActuationEndpoint", "TelemetryEndpoint");
    EXPECT_TRUE(writes.empty());

    PatchRequest samePort;
    samePort.telemetryEndpoint =
        parseEndpoint("quic://10.0.0.9:9096", telemetrySchemes);
    crow::Response res2;
    EXPECT_FALSE(planWrites(res2, samePort, current, writes));
    expectConflict(res2, "ActuationEndpoint", "TelemetryEndpoint");
    EXPECT_TRUE(writes.empty());

    PatchRequest moveBoth;
    moveBoth.telemetryEndpoint =
        parseEndpoint("quic://10.0.0.10:9095", telemetrySchemes);
    moveBoth.actuationEndpoint = "quic://10.0.0.10:9095";
    crow::Response res3;
    ASSERT_TRUE(planWrites(res3, moveBoth, current, writes));
    EXPECT_EQ(dbusOrder(writes),
              (std::vector<std::string>{"Transport", "Port", "Address",
                                        "Actuation.Transport", "Actuation.Port",
                                        "Actuation.Address"}));
    EXPECT_EQ(std::get<std::string>(writes[2].value), "10.0.0.10");
    EXPECT_EQ(std::get<std::string>(writes[5].value), "10.0.0.10");

    // the same telemetry value is still a telemetry write, and equal; on a
    // gateway it does not touch the actuation object
    PatchRequest same;
    same.telemetryEndpoint =
        parseEndpoint("quic://10.0.0.9:9095", telemetrySchemes);
    writes.clear();
    crow::Response res4;
    ASSERT_TRUE(planWrites(res4, same, current, writes));
    EXPECT_EQ(dbusOrder(writes),
              (std::vector<std::string>{"Transport", "Port", "Address"}));
}

TEST(NvidiaNstPlan, ClearingOneDestinationAloneIsRefused)
{
    // clearing one destination while the other stays configured is refused,
    // either way round; clearing both in one PATCH is stored, and so is a
    // clear when the other destination is not configured
    Settings current = gatewaySettings();
    current.actuation.address = "10.0.0.9";
    std::vector<Write> writes;

    PatchRequest clearTelemetry;
    clearTelemetry.clearTelemetryEndpoint = true;
    crow::Response res;
    EXPECT_FALSE(planWrites(res, clearTelemetry, current, writes));
    expectConflict(res, "ActuationEndpoint", "TelemetryEndpoint");
    EXPECT_TRUE(writes.empty());

    PatchRequest clearActuation;
    clearActuation.actuationEndpoint = "";
    crow::Response res2;
    EXPECT_FALSE(planWrites(res2, clearActuation, current, writes));
    expectConflict(res2, "ActuationEndpoint", "TelemetryEndpoint");
    EXPECT_TRUE(writes.empty());

    PatchRequest clearBoth;
    clearBoth.clearTelemetryEndpoint = true;
    clearBoth.actuationEndpoint = "";
    crow::Response res3;
    ASSERT_TRUE(planWrites(res3, clearBoth, current, writes));
    EXPECT_EQ(dbusOrder(writes),
              (std::vector<std::string>{"Address", "Actuation.Address"}));
    EXPECT_EQ(std::get<std::string>(writes[0].value), "");
    EXPECT_EQ(std::get<std::string>(writes[1].value), "");

    // no actuation destination stored: the telemetry clear stands alone
    current.actuation.address.clear();
    writes.clear();
    crow::Response res4;
    ASSERT_TRUE(planWrites(res4, clearTelemetry, current, writes));
    EXPECT_EQ(dbusOrder(writes), (std::vector<std::string>{"Address"}));
}

TEST(NvidiaNstPlan, StoredDifferenceDoesNotLockTheSwitchesOff)
{
    // a pair set different outside Redfish refuses any PATCH that would
    // leave both configured and different with a switch coming on, but a
    // PATCH that only turns switches off is always stored, and the
    // endpoints are then repairable in one PATCH
    Settings current = gatewaySettings(); // telemetry quic://10.0.0.9:9095
    current.actuation.address = "10.0.0.10";
    current.actuation.port = 9095;
    current.actuation.enabled = true;
    current.telemetry.enabled = true;
    std::vector<Write> writes;

    PatchRequest switchOff;
    switchOff.actuationEnabled = false;
    crow::Response res;
    ASSERT_TRUE(planWrites(res, switchOff, current, writes));
    EXPECT_EQ(dbusOrder(writes),
              (std::vector<std::string>{"Actuation.Enabled"}));
    EXPECT_EQ(std::get<bool>(writes[0].value), false);

    PatchRequest bothOff;
    bothOff.actuationEnabled = false;
    bothOff.telemetryEnabled = false;
    writes.clear();
    crow::Response res2;
    ASSERT_TRUE(planWrites(res2, bothOff, current, writes));
    EXPECT_EQ(dbusOrder(writes),
              (std::vector<std::string>{"Actuation.Enabled", "Enabled"}));

    // switches off: a switch coming on with the difference kept is refused
    current.actuation.enabled = false;
    current.telemetry.enabled = false;
    PatchRequest actuationOn;
    actuationOn.actuationEnabled = true;
    writes.clear();
    crow::Response res3;
    EXPECT_FALSE(planWrites(res3, actuationOn, current, writes));
    expectConflict(res3, "ActuationEndpoint", "TelemetryEndpoint");
    EXPECT_TRUE(writes.empty());

    PatchRequest telemetryOn;
    telemetryOn.telemetryEnabled = true;
    crow::Response res4;
    EXPECT_FALSE(planWrites(res4, telemetryOn, current, writes));
    expectConflict(res4, "ActuationEndpoint", "TelemetryEndpoint");
    EXPECT_TRUE(writes.empty());

    // the repair: both endpoints in one PATCH, or the one that differs
    PatchRequest repairBoth;
    repairBoth.telemetryEndpoint =
        parseEndpoint("quic://10.0.0.9:9095", telemetrySchemes);
    repairBoth.actuationEndpoint = "quic://10.0.0.9:9095";
    crow::Response res5;
    ASSERT_TRUE(planWrites(res5, repairBoth, current, writes));
    EXPECT_EQ(dbusOrder(writes),
              (std::vector<std::string>{"Transport", "Port", "Address",
                                        "Actuation.Transport", "Actuation.Port",
                                        "Actuation.Address"}));

    PatchRequest fix;
    fix.actuationEndpoint = "quic://10.0.0.9:9095";
    writes.clear();
    crow::Response res6;
    ASSERT_TRUE(planWrites(res6, fix, current, writes));
    EXPECT_EQ(dbusOrder(writes),
              (std::vector<std::string>{"Actuation.Transport", "Actuation.Port",
                                        "Actuation.Address"}));
}

TEST(NvidiaNstPlan, SwitchOffOnlyIsAlwaysAccepted)
{
    // a PATCH with no endpoint and no switch true is stored without looking
    // at the stored state: whatever is stored (enabled with no destination,
    // a transport the policy no longer allows, an unknown enumeration
    // value, a differing pair), the operator can always switch off
    Settings odd = gatewaySettings();
    odd.telemetry.enabled = true;
    odd.telemetry.address.clear();
    odd.telemetry.transport = "com.nvidia.Telemetry.Nst.Telemetry.Transport.X";
    odd.actuation.enabled = true;
    odd.actuation.address = "10.0.0.10";
    odd.actuation.transport = actuationTransportTcp;
    std::vector<Write> writes;

    PatchRequest telemetryOff;
    telemetryOff.telemetryEnabled = false;
    crow::Response res;
    ASSERT_TRUE(planWrites(res, telemetryOff, odd, writes));
    EXPECT_EQ(dbusOrder(writes), (std::vector<std::string>{"Enabled"}));

    PatchRequest bothOff;
    bothOff.telemetryEnabled = false;
    bothOff.actuationEnabled = false;
    writes.clear();
    crow::Response res2;
    ASSERT_TRUE(planWrites(res2, bothOff, odd, writes));
    EXPECT_EQ(dbusOrder(writes),
              (std::vector<std::string>{"Actuation.Enabled", "Enabled"}));

    // on a producer too
    Settings hmc = producerSettings();
    hmc.telemetry.enabled = true;
    hmc.telemetry.address.clear();
    writes.clear();
    crow::Response res3;
    ASSERT_TRUE(planWrites(res3, telemetryOff, hmc, writes));
    EXPECT_EQ(dbusOrder(writes), (std::vector<std::string>{"Enabled"}));

    // an empty PATCH writes nothing and is stored as it is
    PatchRequest nothing;
    writes.clear();
    crow::Response res4;
    ASSERT_TRUE(planWrites(res4, nothing, odd, writes));
    EXPECT_TRUE(writes.empty());

    // a switch coming on is not a switch-off PATCH: the stored state counts
    PatchRequest mixed;
    mixed.telemetryEnabled = false;
    mixed.actuationEnabled = true;
    crow::Response res5;
    EXPECT_FALSE(planWrites(res5, mixed, odd, writes));
    EXPECT_EQ(res5.result(), boost::beast::http::status::bad_request);
    EXPECT_TRUE(writes.empty());
    EXPECT_TRUE(PatchRequest{}.switchesOffOnly());
    EXPECT_FALSE(mixed.switchesOffOnly());
}

TEST(NvidiaNstPlan, ActuationEndpointSchemeFollowsTheActuationPolicy)
{
    // the scheme selects an Actuation.Transport (quic -> QUICStream, tcp ->
    // TCP) that must be in the actuation object's AllowedTransports; udp
    // has none; a scheme outside the list is refused naming the scheme,
    // anything else is a malformed URI; the format rules are those of
    // TelemetryEndpoint
    Settings current = gatewaySettings(); // policy QUICStream only
    std::vector<Write> writes;

    PatchRequest udp;
    udp.actuationEndpoint = "udp://10.0.0.9:9095";
    crow::Response res;
    EXPECT_FALSE(planWrites(res, udp, current, writes));
    expectPropertyMessage(res, "ActuationEndpoint", "PropertyValueNotInList",
                          "udp");
    EXPECT_TRUE(writes.empty());

    PatchRequest tcp;
    tcp.actuationEndpoint = "tcp://10.0.0.9:9095";
    crow::Response res2;
    EXPECT_FALSE(planWrites(res2, tcp, current, writes));
    expectPropertyMessage(res2, "ActuationEndpoint", "PropertyValueNotInList",
                          "tcp");

    PatchRequest http;
    http.actuationEndpoint = "http://10.0.0.9:9095";
    crow::Response res3;
    EXPECT_FALSE(planWrites(res3, http, current, writes));
    expectPropertyMessage(res3, "ActuationEndpoint", "PropertyValueFormatError",
                          "http://10.0.0.9:9095");

    PatchRequest bad;
    bad.actuationEndpoint = "quic://10.0.0.9:0";
    crow::Response res4;
    EXPECT_FALSE(planWrites(res4, bad, current, writes));
    expectPropertyMessage(res4, "ActuationEndpoint", "PropertyValueFormatError",
                          "quic://10.0.0.9:0");
    EXPECT_TRUE(writes.empty());

    // a policy that allows TCP stores tcp:// with Transport TCP; udp still
    // has no actuation transport whatever the policy
    Settings tcpAllowed = gatewaySettings();
    tcpAllowed.actuation.allowedTransports.reset();
    crow::Response res5;
    ASSERT_TRUE(planWrites(res5, tcp, tcpAllowed, writes));
    EXPECT_EQ(dbusOrder(writes),
              (std::vector<std::string>{"Actuation.Transport", "Actuation.Port",
                                        "Actuation.Address"}));
    EXPECT_EQ(std::get<std::string>(writes[0].value), actuationTransportTcp);
    writes.clear();
    crow::Response res6;
    EXPECT_FALSE(planWrites(res6, udp, tcpAllowed, writes));
    expectPropertyMessage(res6, "ActuationEndpoint", "PropertyValueNotInList",
                          "udp");
}

TEST(NvidiaNstPlan, ActuationOnWithEmptyActuationEndpointIsRefused)
{
    // on a gateway ActuationEnabled true needs an actuation destination:
    // 400 PropertyValueConflict naming ActuationEnabled and
    // ActuationEndpoint; "" is allowed only while actuation stays off
    Settings current = gatewaySettings(); // no actuation destination
    std::vector<Write> writes;

    PatchRequest on;
    on.actuationEnabled = true;
    crow::Response res;
    EXPECT_FALSE(planWrites(res, on, current, writes));
    expectConflict(res, "ActuationEnabled", "ActuationEndpoint");
    EXPECT_TRUE(writes.empty());

    // clear and switch on in one PATCH (telemetry cleared too, so that the
    // clear itself is allowed)
    current.actuation.address = "10.0.0.9";
    PatchRequest clearAndOn;
    clearAndOn.clearTelemetryEndpoint = true;
    clearAndOn.actuationEndpoint = "";
    clearAndOn.actuationEnabled = true;
    crow::Response res2;
    EXPECT_FALSE(planWrites(res2, clearAndOn, current, writes));
    expectConflict(res2, "ActuationEnabled", "ActuationEndpoint");
    EXPECT_TRUE(writes.empty());

    // a stored TCP actuation destination on a gateway is not quic: the
    // switch names ActuationEndpoint
    Settings tcp = gatewaySettings();
    tcp.actuation.address = "10.0.0.9";
    tcp.actuation.transport = actuationTransportTcp;
    crow::Response res3;
    EXPECT_FALSE(planWrites(res3, on, tcp, writes));
    expectConflict(res3, "ActuationEnabled", "ActuationEndpoint");
    EXPECT_TRUE(writes.empty());

    // endpoint and switch in one PATCH: destination first, the switch after
    PatchRequest setAndOn;
    setAndOn.actuationEndpoint = "quic://10.0.0.9:9095";
    setAndOn.actuationEnabled = true;
    crow::Response res4;
    ASSERT_TRUE(planWrites(res4, setAndOn, current, writes));
    EXPECT_EQ(
        dbusOrder(writes),
        (std::vector<std::string>{"Actuation.Transport", "Actuation.Port",
                                  "Actuation.Address", "Actuation.Enabled"}));
}

TEST(NvidiaNstPlan, ActuationOnWithTelemetryNotQuicIsRefused)
{
    // on a gateway both destinations must be non-empty and quic:// while
    // actuation is on
    Settings current = gatewaySettings();
    current.telemetry.transport = telemetryTransportUdp; // udp://10.0.0.9:9095
    current.actuation.address = "10.0.0.9"; // equal host and port, quic
    std::vector<Write> writes;

    PatchRequest on;
    on.actuationEnabled = true;
    crow::Response res;
    EXPECT_FALSE(planWrites(res, on, current, writes));
    expectConflict(res, "ActuationEnabled", "TelemetryEndpoint");
    EXPECT_TRUE(writes.empty());

    // the same in one PATCH: udp telemetry, quic actuation, actuation on
    Settings fresh = gatewaySettings();
    fresh.telemetry.allowedTransports.reset(); // udp admitted by the policy
    PatchRequest all;
    all.telemetryEndpoint =
        parseEndpoint("udp://10.0.0.9:9095", telemetrySchemes);
    all.actuationEndpoint = "quic://10.0.0.9:9095";
    all.actuationEnabled = true;
    crow::Response res2;
    EXPECT_FALSE(planWrites(res2, all, fresh, writes));
    expectConflict(res2, "ActuationEnabled", "TelemetryEndpoint");
    EXPECT_TRUE(writes.empty());

    // no telemetry destination at all: the switch names TelemetryEndpoint
    Settings empty = gatewaySettings();
    empty.telemetry.address.clear();
    empty.actuation.address = "10.0.0.9";
    crow::Response res2b;
    EXPECT_FALSE(planWrites(res2b, on, empty, writes));
    expectConflict(res2b, "ActuationEnabled", "TelemetryEndpoint");

    // with quic:// telemetry the same PATCH is stored in the full order
    all.telemetryEndpoint =
        parseEndpoint("quic://10.0.0.9:9095", telemetrySchemes);
    all.telemetryEnabled = true;
    crow::Response res3;
    ASSERT_TRUE(planWrites(res3, all, fresh, writes));
    EXPECT_EQ(dbusOrder(writes),
              (std::vector<std::string>{
                  "Transport", "Port", "Address", "Actuation.Transport",
                  "Actuation.Port", "Actuation.Address", "Actuation.Enabled",
                  "Enabled"}));
    EXPECT_EQ(std::get<std::string>(writes[0].value),
              telemetryTransportQuicStream);
    EXPECT_EQ(std::get<std::string>(writes[3].value),
              actuationTransportQuicStream);
    EXPECT_EQ(std::get<uint16_t>(writes[4].value), 9095);
    EXPECT_EQ(std::get<std::string>(writes[5].value), "10.0.0.9");
    EXPECT_EQ(std::get<bool>(writes[6].value), true);
    EXPECT_EQ(std::get<bool>(writes[7].value), true);

    // actuation off never needs quic
    PatchRequest off;
    off.actuationEnabled = false;
    writes.clear();
    crow::Response res4;
    ASSERT_TRUE(planWrites(res4, off, current, writes));
    EXPECT_EQ(dbusOrder(writes),
              (std::vector<std::string>{"Actuation.Enabled"}));
}

TEST(NvidiaNstPlan, ProducerRefusesActuationEndpointWrite)
{
    // on a producer Manager (no ingress object) the actuation destination
    // follows the telemetry destination: a PATCH carrying ActuationEndpoint,
    // with any value, is PropertyNotWritable (405), nothing written
    Settings hmc = producerSettings();
    std::vector<Write> writes;
    for (const char* value :
         {"tcp://172.31.13.241:9091", "quic://10.0.0.9:9095", "", "junk"})
    {
        PatchRequest req;
        req.actuationEndpoint = value;
        crow::Response res;
        EXPECT_FALSE(planWrites(res, req, hmc, writes)) << value;
        expectPropertyMessage(res, "ActuationEndpoint", "PropertyNotWritable",
                              "ActuationEndpoint");
        EXPECT_TRUE(writes.empty());
    }
    // also when the PATCH carries writable properties beside it
    PatchRequest mixed;
    mixed.telemetryEnabled = true;
    mixed.actuationEndpoint = "tcp://172.31.13.241:9091";
    crow::Response res;
    EXPECT_FALSE(planWrites(res, mixed, hmc, writes));
    expectPropertyMessage(res, "ActuationEndpoint", "PropertyNotWritable",
                          "ActuationEndpoint");
    EXPECT_TRUE(writes.empty());

    // the producer's actuation switch is not bound to the gateway rules:
    // actuation on with udp telemetry is stored as before
    PatchRequest on;
    on.actuationEnabled = true;
    crow::Response res3;
    ASSERT_TRUE(planWrites(res3, on, hmc, writes));
    EXPECT_EQ(dbusOrder(writes),
              (std::vector<std::string>{"Actuation.Enabled"}));
}

TEST(NvidiaNstPlan, ProducerTelemetryEndpointMovesTheActuationObject)
{
    // on a producer a TelemetryEndpoint write moves the actuation object to
    // the same host and port (Port, Address; its Transport stays TCP, not
    // written); a clear empties both Address values
    Settings hmc = producerSettings();
    std::vector<Write> writes;

    PatchRequest move;
    move.telemetryEndpoint =
        parseEndpoint("udp://172.31.13.242:10001", telemetrySchemes);
    crow::Response res;
    ASSERT_TRUE(planWrites(res, move, hmc, writes));
    EXPECT_EQ(
        dbusOrder(writes),
        (std::vector<std::string>{"Transport", "Port", "Address",
                                  "Actuation.Port", "Actuation.Address"}));
    EXPECT_EQ(std::get<std::string>(writes[0].value), telemetryTransportUdp);
    EXPECT_EQ(std::get<uint16_t>(writes[1].value), 10001);
    EXPECT_EQ(std::get<std::string>(writes[2].value), "172.31.13.242");
    EXPECT_EQ(std::get<uint16_t>(writes[3].value), 10001);
    EXPECT_EQ(std::get<std::string>(writes[4].value), "172.31.13.242");
    // written under the Redfish property that moved it
    EXPECT_EQ(writes[3].redfishProperty, "TelemetryEndpoint");
    EXPECT_EQ(writes[4].redfishProperty, "TelemetryEndpoint");

    // the actuation policy of the producer (TCP) is not consulted: the
    // telemetry scheme is checked against the telemetry policy only
    PatchRequest quic;
    quic.telemetryEndpoint =
        parseEndpoint("quic://172.31.13.242:9095", telemetrySchemes);
    writes.clear();
    crow::Response res2;
    EXPECT_FALSE(planWrites(res2, quic, hmc, writes));
    expectPropertyMessage(res2, "TelemetryEndpoint", "PropertyValueNotInList",
                          "quic");

    PatchRequest clear;
    clear.clearTelemetryEndpoint = true;
    writes.clear();
    crow::Response res3;
    ASSERT_TRUE(planWrites(res3, clear, hmc, writes));
    EXPECT_EQ(dbusOrder(writes),
              (std::vector<std::string>{"Address", "Actuation.Address"}));
    EXPECT_EQ(std::get<std::string>(writes[0].value), "");
    EXPECT_EQ(std::get<std::string>(writes[1].value), "");

    // the lock covers the pair: nothing is written while a switch is on
    hmc.actuation.enabled = true;
    writes.clear();
    crow::Response res4;
    EXPECT_FALSE(planWrites(res4, move, hmc, writes));
    expectConflict(res4, "TelemetryEndpoint", "ActuationEnabled");
    EXPECT_TRUE(writes.empty());
}

TEST(NvidiaNstPlan, ActuationEndpointLockedWhileASwitchIsOn)
{
    // the same lock as TelemetryEndpoint: no change, not even the same
    // value or a clear, while either switch is stored true
    Settings current = gatewaySettings();
    current.actuation.address = "10.0.0.9";
    current.actuation.enabled = true;
    std::vector<Write> writes;

    PatchRequest same;
    same.actuationEndpoint = "quic://10.0.0.9:9095";
    crow::Response res;
    EXPECT_FALSE(planWrites(res, same, current, writes));
    expectConflict(res, "ActuationEndpoint", "ActuationEnabled");
    EXPECT_TRUE(writes.empty());

    PatchRequest clear;
    clear.actuationEndpoint = "";
    clear.actuationEnabled = false; // switching off in the same PATCH
    crow::Response res2;
    EXPECT_FALSE(planWrites(res2, clear, current, writes));
    expectConflict(res2, "ActuationEndpoint", "ActuationEnabled");
    EXPECT_TRUE(writes.empty());

    // TelemetryEnabled on, actuation off: named as the switch that is on
    current.actuation.enabled = false;
    current.telemetry.enabled = true;
    crow::Response res3;
    EXPECT_FALSE(planWrites(res3, same, current, writes));
    expectConflict(res3, "ActuationEndpoint", "TelemetryEnabled");
    EXPECT_TRUE(writes.empty());

    // both endpoints while locked: TelemetryEndpoint is the one named
    PatchRequest both = same;
    both.telemetryEndpoint =
        parseEndpoint("quic://10.0.0.9:9095", telemetrySchemes);
    crow::Response res4;
    EXPECT_FALSE(planWrites(res4, both, current, writes));
    expectConflict(res4, "TelemetryEndpoint", "TelemetryEnabled");
    EXPECT_TRUE(writes.empty());

    // both switches off: the same value is stored
    current.telemetry.enabled = false;
    crow::Response res5;
    ASSERT_TRUE(planWrites(res5, same, current, writes));
    EXPECT_EQ(dbusOrder(writes),
              (std::vector<std::string>{"Actuation.Transport", "Actuation.Port",
                                        "Actuation.Address"}));
}

TEST(NvidiaNstPlan, SwitchingOffWorksWithAnEmptyActuationDestination)
{
    // actuation stored on with no actuation destination (as on a BMC
    // upgraded to this release) does not block a PATCH that turns a switch
    // off: the actuation rules bind the PATCH that turns actuation on
    Settings upgraded = gatewaySettings();
    upgraded.telemetry.enabled = true;
    upgraded.actuation.enabled = true; // actuation Address ""
    std::vector<Write> writes;

    PatchRequest actuationOff;
    actuationOff.actuationEnabled = false;
    crow::Response res;
    ASSERT_TRUE(planWrites(res, actuationOff, upgraded, writes));
    EXPECT_EQ(dbusOrder(writes),
              (std::vector<std::string>{"Actuation.Enabled"}));

    PatchRequest telemetryOff;
    telemetryOff.telemetryEnabled = false;
    writes.clear();
    crow::Response res2;
    ASSERT_TRUE(planWrites(res2, telemetryOff, upgraded, writes));
    EXPECT_EQ(dbusOrder(writes), (std::vector<std::string>{"Enabled"}));

    // and the switch on again is refused until a destination is stored
    PatchRequest actuationOn;
    actuationOn.actuationEnabled = true;
    writes.clear();
    crow::Response res3;
    EXPECT_FALSE(planWrites(res3, actuationOn, upgraded, writes));
    expectConflict(res3, "ActuationEnabled", "ActuationEndpoint");
}

TEST(NvidiaNstPatch, IngressIsAKnownReadOnlyProperty)
{
    // handleNstPatch lists Ingress in readJsonPatch so that a write of it
    // is answered PropertyNotWritable (a known read-only property) and not
    // PropertyUnknown; the handler then refuses before reading D-Bus
    crow::Response res;
    std::error_code ec;
    crow::Request request(
        R"({"Ingress": {"Telemetry": "udp://172.31.13.242:9091"}})", ec);
    request.addHeader(boost::beast::http::field::content_type,
                      "application/json");
    std::optional<bool> telemetryEnabled;
    std::optional<std::string> telemetryEndpoint;
    std::optional<bool> actuationEnabled;
    std::optional<std::string> actuationEndpoint;
    std::optional<nlohmann::json> ingress;
    ASSERT_TRUE(json_util::readJsonPatch(
        request, res, "TelemetryEnabled", telemetryEnabled, "TelemetryEndpoint",
        telemetryEndpoint, "ActuationEnabled", actuationEnabled,
        "ActuationEndpoint", actuationEndpoint, "Ingress", ingress));
    ASSERT_TRUE(ingress);
    messages::propertyNotWritable(res, "Ingress");
    expectPropertyMessage(res, "Ingress", "PropertyNotWritable", "Ingress");

    // ActuationEndpoint is read as text for planWrites to judge
    crow::Response res2;
    crow::Request request2(R"({"ActuationEndpoint": "quic://10.0.0.9"})", ec);
    request2.addHeader(boost::beast::http::field::content_type,
                       "application/json");
    ingress.reset();
    ASSERT_TRUE(json_util::readJsonPatch(
        request2, res2, "TelemetryEnabled", telemetryEnabled,
        "TelemetryEndpoint", telemetryEndpoint, "ActuationEnabled",
        actuationEnabled, "ActuationEndpoint", actuationEndpoint, "Ingress",
        ingress));
    EXPECT_EQ(req(actuationEndpoint), "quic://10.0.0.9");
    EXPECT_FALSE(ingress);
}

TEST(NvidiaNstPatch, ManifestLinksAreKnownReadOnlyProperties)
{
    // GET links both views, so a write of either link is PropertyNotWritable
    // and not PropertyUnknown; the handler answers before reading D-Bus
    for (const char* property : {"SensorManifest", "KnobManifest"})
    {
        App app;
        std::error_code ec;
        crow::Request request(
            crow::Request::Body{
                boost::beast::http::verb::patch,
                std::format("/redfish/v1/Managers/{}/Oem/Nvidia/NST/",
                            BMCWEB_REDFISH_MANAGER_URI_NAME),
                11,
                std::format(R"({{"{}": {{"@odata.id": "/redfish/v1/"}}}})",
                            property)},
            ec);
        request.addHeader(boost::beast::http::field::content_type,
                          "application/json");
        auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
        handleNstPatch(app, request, asyncResp,
                       std::string(BMCWEB_REDFISH_MANAGER_URI_NAME));
        expectPropertyMessage(asyncResp->res, property, "PropertyNotWritable",
                              property);
    }
}

} // namespace
} // namespace redfish::nvidia_nst
