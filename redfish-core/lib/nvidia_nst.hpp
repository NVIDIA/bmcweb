/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES.
 * All rights reserved. SPDX-License-Identifier: Apache-2.0
 *
 * NST streaming telemetry and actuation configuration.
 *
 * One OEM resource per Manager, /redfish/v1/Managers/<id>/Oem/Nvidia/NST,
 * carries the properties the NVIDIA Streaming Telemetry (NST) Protocol
 * Specification (release 1.5.1, section 15.1 "Streaming Telemetry
 * Configuration") defines for Redfish:
 *
 *   TelemetryEnabled   bool    streaming on/off
 *   TelemetryEndpoint  string  udp://host:port or quic://host:port; the
 *                              port may be omitted and then defaults to
 *                              9091 (udp) or 9095 (quic) as the
 *                              specification says
 *   ActuationEnabled   bool    actuation channel on/off
 *   ActuationEndpoint  string  where this Manager's actuation connection
 *                              goes: quic://host:port on a gateway Manager
 *                              (BMC), read/write, port defaults to 9095;
 *                              tcp://host:port on a producer Manager (HMC,
 *                              AMC), read-only, kept at the telemetry
 *                              destination by this layer
 *   Ingress            object  gateway Manager only, read-only: Telemetry
 *                              udp://host:port and Actuation tcp://host:port
 *                              where the gateway listens for the producers
 *                              of the system
 *
 * and nothing the specification does not define (decision of 16 Nov 2026:
 * no Redfish property outside the NST specification until the NST team
 * agrees to extend the schema). The D-Bus Transport enumerations are not
 * exposed; on an endpoint write the Transport is derived from the scheme,
 * udp:// -> UDP, quic:// -> QUICStream, tcp:// -> TCP, so QUICDatagram is
 * reachable only by setting the D-Bus property directly.
 *
 * Backing objects. The resource mirrors three settings objects of
 * xyz.openbmc_project.Settings, one interface each, local enumerations:
 *
 *   /xyz/openbmc_project/telemetry/nst/telemetry
 *     com.nvidia.Telemetry.Nst.Telemetry   every Manager: Enabled,
 *                                          Address, Port, Transport (UDP,
 *                                          QUICStream, QUICDatagram),
 *                                          AllowedTransports
 *   /xyz/openbmc_project/telemetry/nst/actuation
 *     com.nvidia.Telemetry.Nst.Actuation   every Manager: Enabled,
 *                                          Address, Port, Transport (TCP,
 *                                          QUICStream), AllowedTransports
 *   /xyz/openbmc_project/telemetry/nst/ingress
 *     com.nvidia.Telemetry.Nst.Ingress     gateway Manager only: Address,
 *                                          Port, TelemetryProtocol (UDP,
 *                                          TCP), ActuationProtocol (UDP,
 *                                          TCP); read-only platform
 *                                          defaults
 *
 * The older object /xyz/openbmc_project/telemetry/nst with the interface
 * com.nvidia.Telemetry.Nst stays on the bus for one release, deprecated;
 * this code neither reads nor writes it. The objects are read with one
 * GetAll each (readSettings): the telemetry object may be absent (404, as
 * before), the actuation object may not (every Manager has one; 500 with a
 * log), the ingress object decides the shape: present means this is a
 * gateway Manager, absent a producer Manager. Every bmcweb serves its own
 * Manager and the settings objects store configuration only (roles belong
 * to the daemons, on their Participant objects), so nothing else decides
 * the shape. Property names are read as strings; nothing here depends on
 * the generated bindings.
 *
 * GET composes the URIs from the typed properties, each endpoint from its
 * own object with the scheme of that object's Transport (or Protocol)
 * value; an enumeration value this build does not know is logged and read
 * as the channel's default scheme. PATCH splits the URIs again and writes
 * every requested property, one at a time, in a fixed order: the telemetry
 * destination (Transport, Port, Address), the actuation destination
 * (Transport on a gateway, Port, Address), then actuation Enabled, then
 * telemetry Enabled, so a consumer never sees a switch on with a
 * half-written destination.
 *
 * Producer Manager: ActuationEndpoint and Ingress are PropertyNotWritable.
 * A TelemetryEndpoint write moves the actuation object along: its Address
 * and Port are written to the same host and port (its Transport stays as
 * stored, TCP), so the producer's actuation connection always goes to the
 * gateway ingress it streams to.
 *
 * Gateway Manager, one restriction in this release: separate actuation
 * QUIC connections are not supported, so the two destinations are kept
 * equal by this Redfish layer. A PATCH whose effective state (stored
 * values overlaid by the request, ports normalised) would leave both
 * destinations configured and different in host or port is refused with
 * PropertyValueConflict naming ActuationEndpoint and TelemetryEndpoint and
 * a warning in the log; clearing one destination while the other stays
 * configured is refused the same way (clear both in one PATCH); equal
 * endpoints share one QUIC connection, as the specification describes. A
 * PATCH carrying ActuationEnabled true needs a non-empty actuation
 * destination and both destinations quic://.
 *
 * Both destinations are locked while either switch is on: a PATCH that
 * carries TelemetryEndpoint or ActuationEndpoint while TelemetryEnabled or
 * ActuationEnabled is currently true is refused with PropertyValueConflict
 * naming the switch that is on, and nothing is written. The operator flow
 * to move a collector is switches off, endpoints, switches on. A PATCH
 * that only turns switches off (no endpoint in it, no switch true) is
 * always accepted without looking at the stored state, so a stored pair
 * written outside Redfish can never lock the operator out: switch off,
 * then repair the endpoints in one PATCH.
 *
 * An accepted PATCH answers 200 with no body: the HTTP code means stored.
 * The producers and the gateway watch the settings objects and apply the
 * stored settings on their own; the applied state is read with a GET,
 * whose Status block is composed from the participants (an NVIDIA
 * addition beyond the NST specification, present in every build because
 * operators reach the controller through Redfish only). Code = stored,
 * GET Status = applied, the gateway's counters = flowing.
 *
 * Login privilege to read, ConfigureManager to change. Validation at this
 * layer: scheme from the channel's list, host an IP literal (IPv6 in
 * brackets) or a host name, port 1..65535; a malformed URI is rejected
 * with PropertyValueFormatError; a scheme whose Transport is outside the
 * object's AllowedTransports with PropertyValueNotInList naming the
 * scheme; TelemetryEnabled true with no destination with
 * PropertyValueConflict naming both properties.
 *
 * With nvidia-nst-security-policy enabled, the certificate authorities the
 * gateway trusts for the listener are managed at
 * /redfish/v1/Managers/<id>/SecurityPolicy/TLS/Client/TrustedCertificates,
 * backed by the certificate manager's truststoreTlsClient store.
 *
 * With nvidia-nst-client-certificates enabled, the resource is
 * NvidiaNST.v1_1_0 and links ClientCertificates: the certificate the
 * gateway presents when NST Edge requires mutual TLS
 * (nvidia_nst_client_certificates.hpp).
 */
#pragma once

#include "bmcweb_config.h"

#include "app.hpp"
#include "async_resp.hpp"
#include "dbus_utility.hpp"
#include "error_messages.hpp"
#include "http_request.hpp"
#include "http_response.hpp"
#include "logging.hpp"
#include "nvidia_nst_client_certificates.hpp"
#include "nvidia_nst_manifest.hpp"
#include "nvidia_nst_status.hpp"
#include "query.hpp"
#include "registries/privilege_registry.hpp"
#include "security_policy.hpp"
#include "utils/dbus_utils.hpp"
#include "utils/json_utils.hpp"

#include <boost/beast/http/status.hpp>
#include <boost/beast/http/verb.hpp>
#include <boost/system/errc.hpp>
#include <boost/system/error_code.hpp>
#include <boost/system/result.hpp>
#include <boost/url/format.hpp>
#include <boost/url/host_type.hpp>
#include <boost/url/parse.hpp>
#include <boost/url/url_view.hpp>
#include <nlohmann/json.hpp>
#include <sdbusplus/message.hpp>
#include <sdbusplus/unpack_properties.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace redfish
{
namespace nvidia_nst
{

constexpr const char* settingsService = "xyz.openbmc_project.Settings";

// The trust store for CAs the BMC trusts as a TLS client, kept apart from the
// Redfish truststore used for bmcweb login and LDAP: a certificate installed
// there must not be trusted for the connection to the listener.
constexpr std::string_view truststoreService =
    "xyz.openbmc_project.Certs.Manager.Authority.TruststoreTlsClient";
constexpr std::string_view truststorePath =
    "/xyz/openbmc_project/certs/authority/truststoreTlsClient";

// one object per interface; the ingress object is on a gateway Manager only
constexpr const char* telemetryPath =
    "/xyz/openbmc_project/telemetry/nst/telemetry";
constexpr const char* telemetryIface = "com.nvidia.Telemetry.Nst.Telemetry";
constexpr const char* actuationPath =
    "/xyz/openbmc_project/telemetry/nst/actuation";
constexpr const char* actuationIface = "com.nvidia.Telemetry.Nst.Actuation";
constexpr const char* ingressPath =
    "/xyz/openbmc_project/telemetry/nst/ingress";
constexpr const char* ingressIface = "com.nvidia.Telemetry.Nst.Ingress";

// com.nvidia.Telemetry.Nst.Telemetry.Transport on the wire
constexpr std::string_view telemetryTransportUdp =
    "com.nvidia.Telemetry.Nst.Telemetry.Transport.UDP";
constexpr std::string_view telemetryTransportQuicStream =
    "com.nvidia.Telemetry.Nst.Telemetry.Transport.QUICStream";
constexpr std::string_view telemetryTransportQuicDatagram =
    "com.nvidia.Telemetry.Nst.Telemetry.Transport.QUICDatagram";

// com.nvidia.Telemetry.Nst.Actuation.Transport on the wire
constexpr std::string_view actuationTransportTcp =
    "com.nvidia.Telemetry.Nst.Actuation.Transport.TCP";
constexpr std::string_view actuationTransportQuicStream =
    "com.nvidia.Telemetry.Nst.Actuation.Transport.QUICStream";

// com.nvidia.Telemetry.Nst.Ingress.Protocol on the wire
constexpr std::string_view ingressProtocolUdp =
    "com.nvidia.Telemetry.Nst.Ingress.Protocol.UDP";
constexpr std::string_view ingressProtocolTcp =
    "com.nvidia.Telemetry.Nst.Ingress.Protocol.TCP";

constexpr std::string_view schemeUdp = "udp";
constexpr std::string_view schemeQuic = "quic";
constexpr std::string_view schemeTcp = "tcp";

// NST specification 1.5.1 sections 7.4 and 15.1: default ports when omitted
constexpr uint16_t defaultPortUdp = 9091;
constexpr uint16_t defaultPortQuic = 9095;

constexpr std::array<std::string_view, 2> telemetrySchemes = {
    schemeUdp, schemeQuic};

// ActuationEndpoint written to a gateway Manager: quic:// and tcp:// have a
// Transport; udp:// is parsed so that the refusal can name the scheme
// (PropertyValueNotInList) instead of calling the URI malformed.
constexpr std::array<std::string_view, 3> actuationSchemes = {
    schemeQuic, schemeTcp, schemeUdp};

struct Endpoint
{
    std::string scheme;
    std::string host;
    uint16_t port = 0;
};

/** Default port of a scheme per the specification; 0 means the scheme has
 *  no default and the port is mandatory. */
inline uint16_t defaultPort(std::string_view scheme)
{
    if (scheme == schemeUdp)
    {
        return defaultPortUdp;
    }
    if (scheme == schemeQuic)
    {
        return defaultPortQuic;
    }
    return 0;
}

/** RFC 1123 host name: labels of letters, digits and hyphens, 1..63 each,
 *  no leading or trailing hyphen, 253 characters in all at most, and the
 *  last label not all digits (that form is an IP literal, section 2.1). */
inline bool validHostName(std::string_view host)
{
    if (host.empty() || host.size() > 253)
    {
        return false;
    }
    size_t labelLen = 0;
    bool labelAllDigits = true;
    char prev = '.';
    for (char c : host)
    {
        if (c == '.')
        {
            if (labelLen == 0 || prev == '-')
            {
                return false;
            }
            labelLen = 0;
            labelAllDigits = true;
        }
        else
        {
            bool digit = c >= '0' && c <= '9';
            bool alpha = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
            if (!digit && !alpha && (c != '-' || labelLen == 0))
            {
                return false;
            }
            labelAllDigits = labelAllDigits && digit;
            labelLen++;
            if (labelLen > 63)
            {
                return false;
            }
        }
        prev = c;
    }
    return labelLen > 0 && prev != '-' && !labelAllDigits;
}

/**
 * scheme://host[:port] parsed with boost::urls: scheme from the allowed
 * list (case-insensitive), an authority with no user information, no path,
 * query or fragment; host an IPv4 literal, a bracketed IPv6 literal or an
 * RFC 1123 host name; port 1..65535, or omitted when the scheme has a
 * specification default. The returned host carries no brackets.
 */
inline std::optional<Endpoint> parseEndpoint(
    std::string_view uri, std::span<const std::string_view> schemes)
{
    boost::system::result<boost::urls::url_view> url =
        boost::urls::parse_absolute_uri(uri);
    if (!url)
    {
        return std::nullopt;
    }
    std::string scheme(url->scheme());
    for (char& c : scheme)
    {
        if (c >= 'A' && c <= 'Z')
        {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    bool schemeOk = false;
    for (std::string_view s : schemes)
    {
        if (s == scheme)
        {
            schemeOk = true;
        }
    }
    if (!schemeOk)
    {
        return std::nullopt;
    }
    if (!url->has_authority() || url->has_userinfo() ||
        !url->encoded_path().empty() || url->has_query())
    {
        return std::nullopt;
    }
    Endpoint ep;
    ep.scheme = scheme;
    switch (url->host_type())
    {
        case boost::urls::host_type::ipv4:
        case boost::urls::host_type::ipv6:
            ep.host = url->host_address();
            break;
        case boost::urls::host_type::name:
            ep.host = url->host_address();
            if (!validHostName(ep.host))
            {
                return std::nullopt;
            }
            break;
        default:
            return std::nullopt;
    }
    if (url->has_port())
    {
        // port_number() is 0 for an empty or unrepresentable port
        ep.port = url->port_number();
    }
    else
    {
        ep.port = defaultPort(scheme);
    }
    if (ep.port == 0)
    {
        return std::nullopt;
    }
    return ep;
}

/** scheme://host:port; an IPv6 host is bracketed; empty host or port 0
 *  gives an empty string (no destination configured). */
inline std::string composeEndpoint(std::string_view scheme,
                                   std::string_view host, uint16_t port)
{
    if (host.empty() || port == 0)
    {
        return {};
    }
    std::string uri(scheme);
    uri += "://";
    if (host.find(':') != std::string_view::npos)
    {
        uri += '[';
        uri += host;
        uri += ']';
    }
    else
    {
        uri += host;
    }
    uri += ':';
    uri += std::to_string(port);
    return uri;
}

/** Telemetry.Transport value -> URI scheme ("" if unknown). */
inline std::string_view schemeOfTelemetryTransport(std::string_view transport)
{
    if (transport == telemetryTransportUdp)
    {
        return schemeUdp;
    }
    if (transport == telemetryTransportQuicStream ||
        transport == telemetryTransportQuicDatagram)
    {
        return schemeQuic;
    }
    return {};
}

/** Actuation.Transport value -> URI scheme ("" if unknown). */
inline std::string_view schemeOfActuationTransport(std::string_view transport)
{
    if (transport == actuationTransportTcp)
    {
        return schemeTcp;
    }
    if (transport == actuationTransportQuicStream)
    {
        return schemeQuic;
    }
    return {};
}

/** Ingress.Protocol value -> URI scheme ("" if unknown). */
inline std::string_view schemeOfIngressProtocol(std::string_view protocol)
{
    if (protocol == ingressProtocolUdp)
    {
        return schemeUdp;
    }
    if (protocol == ingressProtocolTcp)
    {
        return schemeTcp;
    }
    return {};
}

/**
 * The Telemetry.Transport to store for a telemetry endpoint scheme: udp ->
 * UDP, quic -> QUICStream. The Redfish surface has no way to select
 * QUICDatagram (specification properties only); a quic:// endpoint written
 * here therefore always selects the stream profile, also when the D-Bus
 * property currently holds QUICDatagram.
 */
inline std::string_view telemetryTransportForScheme(std::string_view scheme)
{
    if (scheme == schemeUdp)
    {
        return telemetryTransportUdp;
    }
    return telemetryTransportQuicStream;
}

/** The Actuation.Transport to store for an actuation endpoint scheme: tcp
 *  -> TCP, quic -> QUICStream; "" for a scheme with no actuation
 *  transport (udp). */
inline std::string_view actuationTransportForScheme(std::string_view scheme)
{
    if (scheme == schemeTcp)
    {
        return actuationTransportTcp;
    }
    if (scheme == schemeQuic)
    {
        return actuationTransportQuicStream;
    }
    return {};
}

/** A scheme read from a stored enumeration value, or the channel's default
 *  when the value is one this build does not know: logged, never a failed
 *  GET, so a platform default this build predates cannot take the resource
 *  down. */
inline std::string_view schemeOrDefault(
    std::string_view scheme, std::string_view fallback,
    std::string_view property, std::string_view value)
{
    if (scheme.empty())
    {
        BMCWEB_LOG_ERROR("NST settings: unknown {} value {}", property, value);
        return fallback;
    }
    return scheme;
}

/** com.nvidia.Telemetry.Nst.Telemetry: the streaming destination and
 *  switch of this Manager. */
struct Telemetry
{
    bool enabled = false;
    std::string address;
    uint16_t port = defaultPortUdp;
    std::string transport{telemetryTransportUdp};
    // AllowedTransports: the platform's egress policy, Transport values the
    // machine's settings defaults allow; absent or empty on older settings
    // objects means no restriction. Never rendered (spec only).
    std::optional<std::vector<std::string>> allowedTransports;
};

/** com.nvidia.Telemetry.Nst.Actuation: the actuation destination and
 *  switch of this Manager. On a producer Manager the destination is kept at
 *  the telemetry destination by PATCH (Transport TCP); on a gateway Manager
 *  it is written by PATCH from ActuationEndpoint (Transport QUICStream). */
struct Actuation
{
    bool enabled = false;
    std::string address;
    uint16_t port = defaultPortUdp;
    std::string transport{actuationTransportTcp};
    std::optional<std::vector<std::string>> allowedTransports;
};

/** com.nvidia.Telemetry.Nst.Ingress: where the gateway of this Manager
 *  listens for the producers of the system; read-only platform defaults. */
struct Ingress
{
    std::string address;
    uint16_t port = defaultPortUdp;
    std::string telemetryProtocol{ingressProtocolUdp};
    std::string actuationProtocol{ingressProtocolTcp};
};

/** The three settings objects as read from D-Bus. The ingress object is
 *  present on a gateway Manager only and decides the shape. */
struct Settings
{
    Telemetry telemetry;
    Actuation actuation;
    std::optional<Ingress> ingress;

    bool gateway() const
    {
        return ingress.has_value();
    }
};

inline bool unpackTelemetry(const dbus::utility::DBusPropertiesMap& properties,
                            Telemetry& t)
{
    return sdbusplus::unpackPropertiesNoThrow(
        dbus_utils::UnpackErrorPrinter(), properties, "Enabled", t.enabled,
        "Address", t.address, "Port", t.port, "Transport", t.transport,
        "AllowedTransports", t.allowedTransports);
}

inline bool unpackActuation(const dbus::utility::DBusPropertiesMap& properties,
                            Actuation& a)
{
    return sdbusplus::unpackPropertiesNoThrow(
        dbus_utils::UnpackErrorPrinter(), properties, "Enabled", a.enabled,
        "Address", a.address, "Port", a.port, "Transport", a.transport,
        "AllowedTransports", a.allowedTransports);
}

inline bool unpackIngress(const dbus::utility::DBusPropertiesMap& properties,
                          Ingress& i)
{
    return sdbusplus::unpackPropertiesNoThrow(
        dbus_utils::UnpackErrorPrinter(), properties, "Address", i.address,
        "Port", i.port, "TelemetryProtocol", i.telemetryProtocol,
        "ActuationProtocol", i.actuationProtocol);
}

/** The scheme of the stored telemetry destination; udp when unknown. */
inline std::string_view telemetryScheme(const Telemetry& t)
{
    return schemeOrDefault(schemeOfTelemetryTransport(t.transport), schemeUdp,
                           "Telemetry.Transport", t.transport);
}

/** The scheme of the stored actuation destination; the Manager's default
 *  (quic on a gateway, tcp on a producer) when unknown. */
inline std::string_view actuationScheme(const Settings& s)
{
    return schemeOrDefault(schemeOfActuationTransport(s.actuation.transport),
                           s.gateway() ? schemeQuic : schemeTcp,
                           "Actuation.Transport", s.actuation.transport);
}

/** The link from the Manager's Oem.Nvidia object to this resource
 *  (NvidiaManager v1_13_0 NST). */
inline void addManagerLink(nlohmann::json& oemNvidia,
                           const std::string& managerId)
{
    oemNvidia["NST"]["@odata.id"] = boost::urls::format(
        "/redfish/v1/Managers/{}/Oem/Nvidia/NST", managerId);
}

/** Link the resource from this bmcweb's Manager only on a platform with NST:
 *  the resource reads the NST settings objects, which only the images that
 *  install them have (a CPU-only BMC does not), and is 404 without them. */
inline void addManagerLinkIfPresent(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& managerId)
{
    if (managerId != BMCWEB_REDFISH_MANAGER_URI_NAME)
    {
        return;
    }
    constexpr std::array<std::string_view, 1> interfaces = {telemetryIface};
    dbus::utility::getDbusObject(
        telemetryPath, interfaces,
        [asyncResp, managerId](const boost::system::error_code& ec,
                               const dbus::utility::MapperGetObject& object) {
            if (ec || object.empty())
            {
                BMCWEB_LOG_DEBUG("No NST settings object, no Manager link: {}",
                                 ec);
                return;
            }
            addManagerLink(asyncResp->res.jsonValue, managerId);
        });
}

/** Render the resource body from the settings. Every endpoint is composed
 *  from its own object; the shape follows the ingress object. */
inline void renderSettings(nlohmann::json& json, const std::string& managerId,
                           const Settings& s)
{
    json["@odata.type"] = "#NvidiaNST.v1_1_0.NvidiaNST";
    if constexpr (BMCWEB_NVIDIA_NST_CLIENT_CERTIFICATES)
    {
        // The link is there in both TLS postures: an empty collection is
        // server authentication.
        json["ClientCertificates"]["@odata.id"] =
            nst_client_certificates::collectionUrl(managerId);
    }
    json["@odata.id"] = boost::urls::format(
        "/redfish/v1/Managers/{}/Oem/Nvidia/NST", managerId);
    json["Id"] = "NST";
    json["Name"] = "NST streaming telemetry and actuation configuration";
    json["SensorManifest"]["@odata.id"] = boost::urls::format(
        "/redfish/v1/Managers/{}/Oem/Nvidia/NST/SensorManifest", managerId);
    json["KnobManifest"]["@odata.id"] = boost::urls::format(
        "/redfish/v1/Managers/{}/Oem/Nvidia/NST/KnobManifest", managerId);
    json["TelemetryEnabled"] = s.telemetry.enabled;
    json["TelemetryEndpoint"] = composeEndpoint(
        telemetryScheme(s.telemetry), s.telemetry.address, s.telemetry.port);
    json["ActuationEnabled"] = s.actuation.enabled;
    // straight from the stored actuation object on both Managers: quic://
    // on a gateway, tcp:// on a producer, "" when no destination is stored
    json["ActuationEndpoint"] = composeEndpoint(
        actuationScheme(s), s.actuation.address, s.actuation.port);
    if (s.ingress)
    {
        // where the gateway listens for the producers of the system:
        // telemetry datagrams and actuation connections, same host and
        // port, each with the scheme of its Protocol property (UDP, TCP)
        nlohmann::json& ingress = json["Ingress"];
        ingress["Telemetry"] = composeEndpoint(
            schemeOrDefault(
                schemeOfIngressProtocol(s.ingress->telemetryProtocol),
                schemeUdp, "Ingress.TelemetryProtocol",
                s.ingress->telemetryProtocol),
            s.ingress->address, s.ingress->port);
        ingress["Actuation"] = composeEndpoint(
            schemeOrDefault(
                schemeOfIngressProtocol(s.ingress->actuationProtocol),
                schemeTcp, "Ingress.ActuationProtocol",
                s.ingress->actuationProtocol),
            s.ingress->address, s.ingress->port);
    }
}

/**
 * GetAll failure on the telemetry object: a settings object that is not
 * there is 404, anything else 500. sd-bus reports an unknown object or
 * interface as EBADR, an unknown service as EHOSTUNREACH and an error name
 * outside its map as EIO; all three mean the resource has nothing to show.
 * A property set that does not unpack, or a missing actuation object,
 * arrives here as another code (500).
 */
inline void handleGetAllError(crow::Response& res,
                              const boost::system::error_code& ec)
{
    if (ec.value() == EBADR || ec == boost::system::errc::host_unreachable ||
        ec == boost::system::errc::io_error)
    {
        BMCWEB_LOG_WARNING("NST settings object not found: {}", ec);
        messages::resourceNotFound(res, "NvidiaNST", "NST");
        return;
    }
    BMCWEB_LOG_ERROR("NST settings GetAll failed: {}", ec);
    messages::internalError(res);
}

/** A GetAll error that means the object is not on the bus (sd-bus EBADR
 *  for UnknownObject): the ingress object is then absent and this is a
 *  producer Manager, not an error. */
inline bool objectAbsent(const boost::system::error_code& ec)
{
    return ec.value() == EBADR;
}

inline boost::system::error_code unpackError()
{
    return boost::system::errc::make_error_code(
        boost::system::errc::bad_message);
}

/** The actuation object is on every Manager; its absence is a platform
 *  defect, reported as 500 (never 404: the resource is there). */
inline boost::system::error_code actuationObjectError(
    const boost::system::error_code& ec)
{
    BMCWEB_LOG_ERROR("NST actuation settings object {} not readable: {}",
                     actuationPath, ec);
    return boost::system::errc::make_error_code(
        boost::system::errc::no_such_file_or_directory);
}

using SettingsHandler = std::function<void(const boost::system::error_code& ec,
                                           const Settings& settings)>;

/**
 * Read the three settings objects: GetAll on the telemetry object (its
 * failure is the handler's ec, 404 when absent), on the actuation object
 * (any failure is the handler's ec, 500) and on the ingress object, which
 * may be absent (objectAbsent: producer Manager) and is then left out of
 * Settings; any other failure of its is the handler's ec too.
 */
inline void readSettings(SettingsHandler&& handler)
{
    auto settings = std::make_shared<Settings>();
    auto done = std::make_shared<SettingsHandler>(std::move(handler));
    dbus::utility::getAllProperties(
        settingsService, telemetryPath, telemetryIface,
        [settings, done](const boost::system::error_code& ec,
                         const dbus::utility::DBusPropertiesMap& properties) {
            if (ec)
            {
                (*done)(ec, *settings);
                return;
            }
            if (!unpackTelemetry(properties, settings->telemetry))
            {
                (*done)(unpackError(), *settings);
                return;
            }
            dbus::utility::getAllProperties(
                settingsService, actuationPath, actuationIface,
                [settings,
                 done](const boost::system::error_code& ec2,
                       const dbus::utility::DBusPropertiesMap& actuation) {
                    if (ec2)
                    {
                        (*done)(actuationObjectError(ec2), *settings);
                        return;
                    }
                    if (!unpackActuation(actuation, settings->actuation))
                    {
                        (*done)(unpackError(), *settings);
                        return;
                    }
                    dbus::utility::getAllProperties(
                        settingsService, ingressPath, ingressIface,
                        [settings, done](
                            const boost::system::error_code& ec3,
                            const dbus::utility::DBusPropertiesMap& ingress) {
                            if (ec3 && !objectAbsent(ec3))
                            {
                                (*done)(ec3, *settings);
                                return;
                            }
                            if (!ec3)
                            {
                                Ingress i;
                                if (!unpackIngress(ingress, i))
                                {
                                    (*done)(unpackError(), *settings);
                                    return;
                                }
                                settings->ingress = std::move(i);
                            }
                            (*done)(boost::system::error_code(), *settings);
                        });
                });
        });
}

inline void afterGetNstProperties(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& managerId, const boost::system::error_code& ec,
    const Settings& settings)
{
    if (ec)
    {
        handleGetAllError(asyncResp->res, ec);
        return;
    }
    renderSettings(asyncResp->res.jsonValue, managerId, settings);
    // Status from every com.nvidia.Telemetry.Nst.Participant object on
    // this Manager, found through the mapper (nvidia_nst_status.hpp).
    nvidia_nst_status::addStatus(asyncResp);
}

inline void handleNstGet(App& app, const crow::Request& req,
                         const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
                         const std::string& managerId)
{
    if (!redfish::setUpRedfishRoute(app, req, asyncResp))
    {
        return;
    }
    if (managerId != BMCWEB_REDFISH_MANAGER_URI_NAME)
    {
        messages::resourceNotFound(asyncResp->res, "Manager", managerId);
        return;
    }
    readSettings(std::bind_front(afterGetNstProperties, asyncResp, managerId));
}

/** One typed property write on one settings object; the Redfish name is
 *  used in error messages. */
struct Write
{
    std::string redfishProperty;
    std::string dbusPath;
    std::string dbusInterface;
    std::string dbusProperty;
    std::variant<bool, uint16_t, std::string> value;
};

inline Write telemetryWrite(std::string redfishProperty,
                            std::string dbusProperty,
                            std::variant<bool, uint16_t, std::string> value)
{
    return {std::move(redfishProperty), telemetryPath, telemetryIface,
            std::move(dbusProperty), std::move(value)};
}

inline Write actuationWrite(std::string redfishProperty,
                            std::string dbusProperty,
                            std::variant<bool, uint16_t, std::string> value)
{
    return {std::move(redfishProperty), actuationPath, actuationIface,
            std::move(dbusProperty), std::move(value)};
}

/**
 * The reply once every requested property is stored: 200 with no body. The
 * code says stored; nothing after the store (a participant that does not
 * answer, a collector that is not reachable) changes it, and the response
 * is not held for any of it. The applied state is read with a GET, whose
 * Status block is composed from the participants.
 */
inline void replyStored(crow::Response& res)
{
    res.jsonValue = nlohmann::json();
    res.result(boost::beast::http::status::ok);
}

/**
 * Write the properties one after the other, in list order, stopping at the
 * first failure (afterSetProperty has then written the error to the
 * response). Sequential so that a switch is never observed on before the
 * destination it depends on is complete.
 */
inline void writeSettings(const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
                          const std::shared_ptr<std::vector<Write>>& writes,
                          size_t index)
{
    if (index >= writes->size())
    {
        // Every property is stored: 200 with no body whatever follows. The
        // participants watch the settings objects and act on the stored
        // values on their own; nothing here waits for them.
        replyStored(asyncResp->res);
        return;
    }
    const Write& w = (*writes)[index];
    std::visit(
        [&asyncResp, &writes, &w, index](const auto& value) {
            dbus::utility::setProperty(
                settingsService, w.dbusPath, w.dbusInterface, w.dbusProperty,
                value,
                [asyncResp, writes, index, redfishProperty = w.redfishProperty,
                 jsonValue = nlohmann::json(
                     value)](const boost::system::error_code& ec,
                             const sdbusplus::message_t& msg) {
                    details::afterSetProperty(asyncResp, redfishProperty,
                                              jsonValue, ec, msg);
                    if (ec)
                    {
                        return;
                    }
                    writeSettings(asyncResp, writes, index + 1);
                });
        },
        w.value);
}

/** What a PATCH asked for, after syntax validation. */
struct PatchRequest
{
    std::optional<bool> telemetryEnabled;
    std::optional<Endpoint> telemetryEndpoint; // set when a non-empty URI
    bool clearTelemetryEndpoint = false;       // "" was given
    std::optional<bool> actuationEnabled;
    // ActuationEndpoint as given ("" clears it). Kept as text: whether it
    // is writable at all, and then its syntax, is decided against the
    // current settings in planWrites, since the shape of this Manager is
    // read from them.
    std::optional<std::string> actuationEndpoint;

    bool carriesAnEndpoint() const
    {
        return telemetryEndpoint.has_value() || clearTelemetryEndpoint ||
               actuationEndpoint.has_value();
    }

    /** Only switches, none of them true: accepted without looking at the
     *  stored state. */
    bool switchesOffOnly() const
    {
        return !carriesAnEndpoint() && !telemetryEnabled.value_or(false) &&
               !actuationEnabled.value_or(false);
    }
};

/** The Transport a scheme selects must be one the object's AllowedTransports
 *  lists; absent or empty means no restriction. */
inline bool transportAllowed(
    const std::optional<std::vector<std::string>>& allowed,
    std::string_view transport)
{
    return !allowed || allowed->empty() ||
           std::ranges::find(*allowed, transport) != allowed->end();
}

/**
 * Resolve the request against the current settings and build the ordered
 * write list. Every property the request addresses is written (the current
 * values only decide validity, so two writers racing on the same object
 * cannot leave a value unwritten). Returns false after writing a 4xx to
 * the response.
 */
inline bool planWrites(crow::Response& res, const PatchRequest& req,
                       const Settings& current, std::vector<Write>& writes)
{
    // A PATCH that only turns switches off is always stored, whatever the
    // stored destinations look like: an operator can always switch off and
    // then repair the endpoints, also after a pair written outside Redfish.
    if (req.switchesOffOnly())
    {
        if (req.actuationEnabled)
        {
            writes.push_back(
                actuationWrite("ActuationEnabled", "Enabled", false));
        }
        if (req.telemetryEnabled)
        {
            writes.push_back(
                telemetryWrite("TelemetryEnabled", "Enabled", false));
        }
        return true;
    }

    const bool gateway = current.gateway();
    // ActuationEndpoint is written on a gateway Manager only; a producer
    // Manager keeps its actuation destination at the telemetry destination
    // and refuses a write of it, whatever the value.
    if (req.actuationEndpoint && !gateway)
    {
        messages::propertyNotWritable(res, "ActuationEndpoint");
        return false;
    }
    std::optional<Endpoint> actuationEndpoint;
    bool clearActuationEndpoint = false;
    std::string actuationTransport = current.actuation.transport;
    if (req.actuationEndpoint)
    {
        if (req.actuationEndpoint->empty())
        {
            clearActuationEndpoint = true;
        }
        else
        {
            actuationEndpoint =
                parseEndpoint(*req.actuationEndpoint, actuationSchemes);
            if (!actuationEndpoint)
            {
                messages::propertyValueFormatError(res, *req.actuationEndpoint,
                                                   "ActuationEndpoint");
                return false;
            }
            // The Transport the scheme selects must exist and be one the
            // actuation policy allows; checked before any write, naming the
            // offending scheme
            std::string_view transport =
                actuationTransportForScheme(actuationEndpoint->scheme);
            if (transport.empty() ||
                !transportAllowed(current.actuation.allowedTransports,
                                  transport))
            {
                messages::propertyValueNotInList(res, actuationEndpoint->scheme,
                                                 "ActuationEndpoint");
                return false;
            }
            actuationTransport = std::string(transport);
        }
    }
    const bool actuationDestinationChanges = req.actuationEndpoint.has_value();

    // effective telemetry destination after this PATCH
    std::string address = current.telemetry.address;
    uint16_t port = current.telemetry.port;
    std::string transport = current.telemetry.transport;
    const bool destinationChanges =
        req.telemetryEndpoint.has_value() || req.clearTelemetryEndpoint;
    if (req.telemetryEndpoint)
    {
        address = req.telemetryEndpoint->host;
        port = req.telemetryEndpoint->port;
        transport = std::string(
            telemetryTransportForScheme(req.telemetryEndpoint->scheme));
        if (!transportAllowed(current.telemetry.allowedTransports, transport))
        {
            messages::propertyValueNotInList(res, req.telemetryEndpoint->scheme,
                                             "TelemetryEndpoint");
            return false;
        }
    }
    else if (req.clearTelemetryEndpoint)
    {
        address.clear();
    }
    // Both destinations are locked while either switch is currently on.
    // The request is refused as a whole, even when it also turns the switch
    // off: the operator flow is switches off, endpoints, switches on, in
    // separate PATCHes. The message names the switch that is on.
    if ((destinationChanges || actuationDestinationChanges) &&
        (current.telemetry.enabled || current.actuation.enabled))
    {
        messages::propertyValueConflict(
            res, destinationChanges ? "TelemetryEndpoint" : "ActuationEndpoint",
            current.telemetry.enabled ? "TelemetryEnabled"
                                      : "ActuationEnabled");
        return false;
    }
    bool enabled = req.telemetryEnabled.value_or(current.telemetry.enabled);
    if (enabled && address.empty())
    {
        // enable with no destination: the request carried TelemetryEnabled
        // true, or the stored state is enabled with no address (set outside
        // Redfish) and the request leaves it so
        messages::propertyValueConflict(res, "TelemetryEnabled",
                                        "TelemetryEndpoint");
        return false;
    }

    // effective actuation destination after this PATCH
    std::string actuationAddress = current.actuation.address;
    uint16_t actuationPort = current.actuation.port;
    if (gateway)
    {
        if (actuationEndpoint)
        {
            actuationAddress = actuationEndpoint->host;
            actuationPort = actuationEndpoint->port;
        }
        else if (clearActuationEndpoint)
        {
            actuationAddress.clear();
        }
        // Separate actuation QUIC connections are not supported in this
        // release: no PATCH may leave both destinations configured and
        // different, whichever property it carried (one shared QUIC
        // connection, as the specification describes for equal endpoints).
        if (!actuationAddress.empty() && !address.empty() &&
            (actuationAddress != address || actuationPort != port))
        {
            BMCWEB_LOG_WARNING(
                "NST: ActuationEndpoint {}:{} differs from TelemetryEndpoint "
                "{}:{}; separate actuation connections are not supported in "
                "this release",
                actuationAddress, actuationPort, address, port);
            messages::propertyValueConflict(res, "ActuationEndpoint",
                                            "TelemetryEndpoint");
            return false;
        }
        // Clearing one destination while the other stays configured leaves
        // the pair inconsistent: both are cleared in one PATCH.
        if ((req.clearTelemetryEndpoint && !actuationAddress.empty()) ||
            (clearActuationEndpoint && !address.empty()))
        {
            messages::propertyValueConflict(res, "ActuationEndpoint",
                                            "TelemetryEndpoint");
            return false;
        }
        // The specification's rule for the switch: a PATCH that carries
        // ActuationEnabled true needs a non-empty actuation destination and
        // both destinations quic://.
        if (req.actuationEnabled.value_or(false))
        {
            if (actuationAddress.empty() ||
                schemeOfActuationTransport(actuationTransport) != schemeQuic)
            {
                messages::propertyValueConflict(res, "ActuationEnabled",
                                                "ActuationEndpoint");
                return false;
            }
            if (address.empty() ||
                schemeOfTelemetryTransport(transport) != schemeQuic)
            {
                messages::propertyValueConflict(res, "ActuationEnabled",
                                                "TelemetryEndpoint");
                return false;
            }
        }
    }
    else if (destinationChanges)
    {
        // producer Manager: the actuation object follows the telemetry
        // destination (same host and port; its Transport stays as stored)
        actuationAddress = address;
        actuationPort = port;
    }

    // Fixed order. The destination fields come first: when they are written
    // both switches are off (checked above), so no consumer sees a switch on
    // against a half-written destination. Telemetry destination, actuation
    // destination, then actuation Enabled, then telemetry Enabled.
    if (req.telemetryEndpoint)
    {
        // Transport follows the scheme of the endpoint being written
        writes.push_back(
            telemetryWrite("TelemetryEndpoint", "Transport", transport));
        writes.push_back(telemetryWrite("TelemetryEndpoint", "Port", port));
    }
    if (destinationChanges)
    {
        writes.push_back(
            telemetryWrite("TelemetryEndpoint", "Address", address));
    }
    if (gateway)
    {
        if (actuationEndpoint)
        {
            writes.push_back(actuationWrite("ActuationEndpoint", "Transport",
                                            actuationTransport));
            writes.push_back(
                actuationWrite("ActuationEndpoint", "Port", actuationPort));
        }
        if (actuationDestinationChanges)
        {
            writes.push_back(actuationWrite("ActuationEndpoint", "Address",
                                            actuationAddress));
        }
    }
    else if (destinationChanges)
    {
        // the producer's actuation destination, written under the Redfish
        // property that moved it
        if (req.telemetryEndpoint)
        {
            writes.push_back(
                actuationWrite("TelemetryEndpoint", "Port", actuationPort));
        }
        writes.push_back(
            actuationWrite("TelemetryEndpoint", "Address", actuationAddress));
    }
    if (req.actuationEnabled)
    {
        writes.push_back(actuationWrite("ActuationEnabled", "Enabled",
                                        *req.actuationEnabled));
    }
    if (req.telemetryEnabled)
    {
        writes.push_back(telemetryWrite("TelemetryEnabled", "Enabled",
                                        *req.telemetryEnabled));
    }
    return true;
}

inline void afterGetForPatch(
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::shared_ptr<PatchRequest>& req,
    const boost::system::error_code& ec, const Settings& current)
{
    if (ec)
    {
        handleGetAllError(asyncResp->res, ec);
        return;
    }
    auto writes = std::make_shared<std::vector<Write>>();
    if (!planWrites(asyncResp->res, *req, current, *writes))
    {
        return;
    }
    if (writes->empty())
    {
        replyStored(asyncResp->res); // nothing to write: stored as it is
        return;
    }
    writeSettings(asyncResp, writes, 0);
}

inline void handleNstPatch(App& app, const crow::Request& req,
                           const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
                           const std::string& managerId)
{
    if (!redfish::setUpRedfishRoute(app, req, asyncResp))
    {
        return;
    }
    if (managerId != BMCWEB_REDFISH_MANAGER_URI_NAME)
    {
        messages::resourceNotFound(asyncResp->res, "Manager", managerId);
        return;
    }
    std::optional<bool> telemetryEnabled;
    std::optional<std::string> telemetryEndpoint;
    std::optional<bool> actuationEnabled;
    std::optional<std::string> actuationEndpoint;
    std::optional<nlohmann::json> ingress;
    std::optional<nlohmann::json> clientCertificates;
    std::optional<nlohmann::json> sensorManifest;
    std::optional<nlohmann::json> knobManifest;
    // readJsonPatch rejects any property outside this list as
    // PropertyUnknown (400): the resource has specification properties only.
    // Ingress, ClientCertificates and the two manifest links are listed so
    // that a write of them is PropertyNotWritable, the reply for a known
    // read-only property; certificate material is never a PATCH of this
    // resource.
    if (!json_util::readJsonPatch(
            req, asyncResp->res, "TelemetryEnabled", telemetryEnabled,
            "TelemetryEndpoint", telemetryEndpoint, "ActuationEnabled",
            actuationEnabled, "ActuationEndpoint", actuationEndpoint, "Ingress",
            ingress, "ClientCertificates", clientCertificates, "SensorManifest",
            sensorManifest, "KnobManifest", knobManifest))
    {
        return;
    }
    if (ingress)
    {
        messages::propertyNotWritable(asyncResp->res, "Ingress");
        return;
    }
    if (clientCertificates)
    {
        if constexpr (BMCWEB_NVIDIA_NST_CLIENT_CERTIFICATES)
        {
            messages::propertyNotWritable(asyncResp->res, "ClientCertificates");
        }
        else
        {
            messages::propertyUnknown(asyncResp->res, "ClientCertificates");
        }
        return;
    }
    if (sensorManifest)
    {
        messages::propertyNotWritable(asyncResp->res, "SensorManifest");
        return;
    }
    if (knobManifest)
    {
        messages::propertyNotWritable(asyncResp->res, "KnobManifest");
        return;
    }
    auto patch = std::make_shared<PatchRequest>();
    patch->telemetryEnabled = telemetryEnabled;
    patch->actuationEnabled = actuationEnabled;
    patch->actuationEndpoint = actuationEndpoint;
    if (telemetryEndpoint)
    {
        if (telemetryEndpoint->empty())
        {
            patch->clearTelemetryEndpoint = true;
        }
        else
        {
            patch->telemetryEndpoint =
                parseEndpoint(*telemetryEndpoint, telemetrySchemes);
            if (!patch->telemetryEndpoint)
            {
                messages::propertyValueFormatError(
                    asyncResp->res, *telemetryEndpoint, "TelemetryEndpoint");
                return;
            }
        }
    }
    // The current values are needed to validate a partial PATCH (enable
    // without a destination), the endpoint lock (no destination change
    // while a switch is on), the shape of this Manager (the ingress object
    // present) and the rules that keep the two destinations equal.
    readSettings(std::bind_front(afterGetForPatch, asyncResp, patch));
}

/** The manifest views exist only where the NST resource does: without the
 *  telemetry settings object this Manager has no NST, and both views are
 *  404 like the resource itself. Another lookup failure is 500. */
inline void afterManifestNstLookup(
    nvidia_nst_manifest::Kind kind,
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& managerId, const boost::system::error_code& ec,
    const dbus::utility::MapperGetObject& object)
{
    const char* view = nvidia_nst_manifest::segmentOf(kind);
    if (ec && !isObjectMapperNotFound(ec))
    {
        BMCWEB_LOG_ERROR("NST settings lookup for {} failed: {}", view, ec);
        messages::internalError(asyncResp->res);
        return;
    }
    if (ec || object.empty())
    {
        BMCWEB_LOG_DEBUG("No NST settings object, no {}", view);
        messages::resourceNotFound(asyncResp->res, view, view);
        return;
    }
    nvidia_nst_manifest::getManifest(kind, asyncResp, managerId);
}

inline void handleManifestGet(
    nvidia_nst_manifest::Kind kind, App& app, const crow::Request& req,
    const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
    const std::string& managerId)
{
    if (!redfish::setUpRedfishRoute(app, req, asyncResp))
    {
        return;
    }
    if (managerId != BMCWEB_REDFISH_MANAGER_URI_NAME)
    {
        messages::resourceNotFound(asyncResp->res, "Manager", managerId);
        return;
    }
    constexpr std::array<std::string_view, 1> interfaces = {telemetryIface};
    dbus::utility::getDbusObjectReportNotFound(
        telemetryPath, interfaces,
        std::bind_front(afterManifestNstLookup, kind, asyncResp, managerId));
}

} // namespace nvidia_nst

inline void requestRoutesNvidiaNst(App& app)
{
    BMCWEB_ROUTE(app, "/redfish/v1/Managers/<str>/Oem/Nvidia/NST/")
        .privileges(redfish::privileges::getManager)
        .methods(boost::beast::http::verb::get)(
            std::bind_front(nvidia_nst::handleNstGet, std::ref(app)));
    BMCWEB_ROUTE(app, "/redfish/v1/Managers/<str>/Oem/Nvidia/NST/")
        .privileges(redfish::privileges::patchManager)
        .methods(boost::beast::http::verb::patch)(
            std::bind_front(nvidia_nst::handleNstPatch, std::ref(app)));
    // Read-only sensor manifest and knob manifest views
    // (nvidia_nst_manifest.hpp).
    BMCWEB_ROUTE(app,
                 "/redfish/v1/Managers/<str>/Oem/Nvidia/NST/SensorManifest/")
        .privileges(redfish::privileges::getManager)
        .methods(boost::beast::http::verb::get)(
            std::bind_front(nvidia_nst::handleManifestGet,
                            nvidia_nst_manifest::Kind::Sensor, std::ref(app)));
    BMCWEB_ROUTE(app, "/redfish/v1/Managers/<str>/Oem/Nvidia/NST/KnobManifest/")
        .privileges(redfish::privileges::getManager)
        .methods(boost::beast::http::verb::get)(
            std::bind_front(nvidia_nst::handleManifestGet,
                            nvidia_nst_manifest::Kind::Knob, std::ref(app)));
    if constexpr (BMCWEB_NVIDIA_NST_SECURITY_POLICY)
    {
        requestRoutesSecurityPolicy(app,
                                    {.service = nvidia_nst::truststoreService,
                                     .path = nvidia_nst::truststorePath});
    }
    if constexpr (BMCWEB_NVIDIA_NST_CLIENT_CERTIFICATES)
    {
        requestRoutesNvidiaNstClientCertificates(app);
    }
}

} // namespace redfish
