# NST streaming telemetry: the Redfish resource on the Manager

This document describes the change that adds the NST resource and its two
manifest views to bmcweb. It states what is exposed, what the NVIDIA Streaming
Telemetry (NST) Protocol Specification (release 1.5.1, chapter 15 "Redfish
Requirements") asks for, what is deliberately not in this change, and how each
commit maps to its test and its evidence. Code locations are given by function
name in `redfish-core/lib/nvidia_nst.hpp`; the manifest views are in
`redfish-core/lib/nvidia_nst_manifest.hpp`.

## Purpose

The NST specification (15.1) requires that streaming telemetry be configurable
through Redfish under a vendor OEM path, and that implementations document the
path they chose. This is that documentation.

| URI                                                       | Verbs      | Privilege                     | Code                                                                                      |
| --------------------------------------------------------- | ---------- | ----------------------------- | ----------------------------------------------------------------------------------------- |
| `/redfish/v1/Managers/<id>/Oem/Nvidia/NST`                | GET, PATCH | Login (GET), ConfigureManager | `redfish-core/lib/nvidia_nst.hpp`, `requestRoutesNvidiaNst`                               |
| `/redfish/v1/Managers/<id>/Oem/Nvidia/NST/SensorManifest` | GET        | Login                         | `redfish-core/lib/nvidia_nst.hpp`, `handleManifestGet`; body in `nvidia_nst_manifest.hpp` |
| `/redfish/v1/Managers/<id>/Oem/Nvidia/NST/KnobManifest`   | GET        | Login                         | `redfish-core/lib/nvidia_nst.hpp`, `handleManifestGet`; body in `nvidia_nst_manifest.hpp` |

`<id>` is the one Manager of this bmcweb (`BMCWEB_REDFISH_MANAGER_URI_NAME`,
checked in `handleNstGet`, `handleNstPatch` and `handleManifestGet`); any other
id is 404. The resource exists on both Managers of a VR-NVL system: on the BMC
it is the policy input of the NST gateway, on the HMC it is what the producers
(nsmd, pldmd through nvidia-tal) react to. The Manager resource links it as
`Oem.Nvidia.NST` (NvidiaManager v1_13_0, `nvidia_nst::addManagerLinkIfPresent`,
called from `extendManagerOEM`) only when the NST telemetry settings object
(`/xyz/openbmc_project/telemetry/nst/telemetry`) is on D-Bus: a platform without
NST (a CPU-only BMC, whose image does not install the NST settings) shows no
link, and the resource itself is 404 there.

The NST resource links its two manifest views as `SensorManifest` and
`KnobManifest` (`renderSettings`). The views exist only where the resource does:
without the NST telemetry settings object they are 404 too
(`nvidia_nst::handleManifestGet`, `afterManifestNstLookup`).

## The configuration resource

`@odata.type` `#NvidiaNST.v1_1_0.NvidiaNST` (the `ClientCertificates` link only
when `nvidia-nst-client-certificates` is enabled, see "Client certificates"),
schema `redfish-core/schema/oem/nvidia/csdl/NvidiaNST_v1.xml`.

| Property            | Type    | Specification 15.1 | Meaning                                                                                                                                                                                                                                                                                                                                                                                                                                                                   |
| ------------------- | ------- | ------------------ | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `Name`              | string  | base `Resource`    | `NST streaming telemetry and actuation configuration` on both Managers                                                                                                                                                                                                                                                                                                                                                                                                    |
| `TelemetryEnabled`  | boolean | yes                | streaming on or off                                                                                                                                                                                                                                                                                                                                                                                                                                                       |
| `TelemetryEndpoint` | string  | yes                | `udp://host:port` or `quic://host:port`; port omitted on write takes the specification default (9091 udp, 9095 quic, `defaultPortUdp`, `defaultPortQuic`); empty string = no destination                                                                                                                                                                                                                                                                                  |
| `ActuationEnabled`  | boolean | yes                | actuation channel on or off (specification chapter 14)                                                                                                                                                                                                                                                                                                                                                                                                                    |
| `ActuationEndpoint` | string  | yes                | where this Manager's actuation connection goes, composed from the actuation settings object on both Managers (`scheme://Address:Port`, empty string = no destination). Gateway Manager (BMC): `quic://host:port`, read/write, port omitted on write is 9095. Producer Manager (HMC, AMC): `tcp://host:port`, read-only; bmcweb keeps the object at the telemetry destination on every `TelemetryEndpoint` write (TCP is the specification's in-system actuation protocol) |
| `Ingress`           | object  | yes                | gateway Manager only, read-only, from the ingress settings object: `Telemetry` = `udp://Address:Port`, `Actuation` = `tcp://Address:Port` (schemes from `TelemetryProtocol` and `ActuationProtocol`), where the gateway of this BMC listens for the producers of the system; the key is absent when the object is                                                                                                                                                         |
| `SensorManifest`    | link    | no (15.4, draft)   | link to the sensor manifest view of this Manager (see The manifest views)                                                                                                                                                                                                                                                                                                                                                                                                 |
| `KnobManifest`      | link    | no (15.5, draft)   | link to the knob manifest view of this Manager (see The manifest views)                                                                                                                                                                                                                                                                                                                                                                                                   |

The resource carries no property outside the specification (decision of 16 Nov
2026: no Redfish property outside the NST specification until the NST team
agrees to extend the schema); every section 15.1 property is served. The
exceptions are the `SensorManifest` and `KnobManifest` links (NvidiaNST v1_1_0):
the specification defines the two views but no link to them, and the
specification change that adds the links is pending.

### Shape: which Manager gets which properties

Every bmcweb serves its own Manager (`BMCWEB_REDFISH_MANAGER_URI_NAME`), so the
shape of the resource is decided neither by a build flag nor by comparing
Manager ids, and the settings objects store configuration only (roles belong to
the daemons, on their `Participant` objects). One rule decides the shape
(`Settings::gateway`): the ingress settings object present means a gateway
Manager, absent means a producer Manager. On a gateway Manager
`ActuationEndpoint` is writable (`quic://`) and `Ingress` is rendered; on a
producer Manager `ActuationEndpoint` is read-only (`tcp://`, the actuation
object is written by bmcweb to follow the telemetry destination) and the
`Ingress` key is absent. The two `AllowedTransports` policies do not shape the
resource; each keeps its one job, the scheme check on a write of its endpoint.

### Actuation endpoint rules

Producer Manager. A PATCH that carries `ActuationEndpoint` with a string value,
the empty string included, is `PropertyNotWritable` (405, the code the message
registry gives it). The JSON checks of `readJsonPatch` run before this shape
check, so a non-string value (a number, `null`) for `ActuationEndpoint` is 400
`PropertyValueTypeError`, and when the same PATCH also carries a malformed
`TelemetryEndpoint` the 400 `PropertyValueFormatError` for that property is the
reply; the request is refused either way. The producer's actuation switch has no
destination check of its own in this release: `ActuationEnabled` true is stored
on the producer Manager also when the destinations are empty, because its
actuation object always follows the telemetry destination (next sentence) and
the producer daemons start their actuation channel only while they stream. The
gateway Manager's rule (non-empty `quic://` destinations, below) is not applied
on a producer; the two Managers are aligned in a follow-up change together with
the actuation-only start described under Status. The actuation object is written
by bmcweb all the same: every `TelemetryEndpoint` write also writes the
actuation object's `Port` and `Address` to the same host and port (its
`Transport` is left as stored, `TCP`), and a clear empties both `Address`
values, so the producer's actuation connection always goes to the gateway
ingress it streams to. The scheme of a `TelemetryEndpoint` write is checked
against the telemetry object's `AllowedTransports` only.

Gateway Manager. `ActuationEndpoint` is parsed like `TelemetryEndpoint`
(`parseEndpoint`, port omitted is 9095 for `quic`); the scheme selects the
actuation `Transport` (`quic` -> `QUICStream`, `tcp` -> `TCP`), which must be in
the actuation object's `AllowedTransports` (`QUICStream` only on the BMC):
otherwise, and for `udp://` which has no actuation transport, 400
`PropertyValueNotInList` naming the scheme; anything else is 400
`PropertyValueFormatError`. Deviation from specification 1.5.1 section 15.1,
stated here in words: separate actuation QUIC connections are not supported in
this release, so the two destinations are kept equal by the Redfish layer; the
gateway will announce the capability on its `Participant` object when it is
supported. `planWrites` computes the effective telemetry and actuation
destinations after the PATCH (stored values overlaid by the request, ports
normalised: omitted `udp` 9091, omitted `quic` 9095) and refuses with 400
`PropertyValueConflict` naming `ActuationEndpoint` and `TelemetryEndpoint`,
whichever property the request carried, any PATCH that would leave both
destinations configured and different in host or port (a warning is logged:
separate actuation connections are not supported in this release), and any PATCH
that clears one destination while the other stays configured (clear both in one
PATCH). Telemetry and actuation then share one QUIC connection, as the
specification describes for equal endpoints. The specification's rule for the
switch applies: a PATCH that carries `ActuationEnabled` true needs a non-empty
`quic://` actuation destination (400 `PropertyValueConflict` naming
`ActuationEnabled` and `ActuationEndpoint`) and a non-empty `quic://`
`TelemetryEndpoint` (400 `PropertyValueConflict` naming `ActuationEnabled` and
`TelemetryEndpoint`); the empty string is accepted only while actuation is, and
stays, off. `ActuationEnabled` true alone (`TelemetryEnabled` false) is accepted
on both Managers when those checks pass; what the participants then do differs
between the Managers and is stated under Status.

Switch-off rule, both Managers. A PATCH that only turns switches off
(`TelemetryEnabled` false and/or `ActuationEnabled` false, no endpoint in the
request, no switch true) is always accepted and written without any check of the
stored state (`PatchRequest::switchesOffOnly`): a pair written outside Redfish,
a stored switch on with no destination or a transport the policy no longer
allows can never lock the operator out. The flow is switches off, then the
endpoints repaired in one PATCH, then switches on.

On both Managers a PATCH that carries `Ingress`, `SensorManifest` or
`KnobManifest` is `PropertyNotWritable`; the handler lists `ActuationEndpoint`,
`Ingress` and the two manifest links in `readJsonPatch` so that they are known
read-only properties where they are read-only, not `PropertyUnknown`. Any
property outside the list is still rejected by `readJsonPatch` as
`PropertyUnknown` (`handleNstPatch`, test
`NvidiaNstPatch.TransportProfileIsAnUnknownProperty`).

### Backing D-Bus objects

The resource mirrors three settings objects of the service
`xyz.openbmc_project.Settings` (`settingsService`), one interface each, each
interface with its own enumerations:

| Object path                                    | Interface                            | Manager            | Properties                                                                                                                                                                                                                                     | Code                              |
| ---------------------------------------------- | ------------------------------------ | ------------------ | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | --------------------------------- |
| `/xyz/openbmc_project/telemetry/nst/telemetry` | `com.nvidia.Telemetry.Nst.Telemetry` | every Manager      | `Enabled` (bool), `Address` (string), `Port` (uint16), `Transport` (enum `Telemetry.Transport`: `UDP`, `QUICStream`, `QUICDatagram`), `AllowedTransports` (array of that enum)                                                                 | `telemetryPath`, `telemetryIface` |
| `/xyz/openbmc_project/telemetry/nst/actuation` | `com.nvidia.Telemetry.Nst.Actuation` | every Manager      | `Enabled` (bool), `Address` (string), `Port` (uint16), `Transport` (enum `Actuation.Transport`: `TCP`, `QUICStream`), `AllowedTransports` (array of that enum); written by PATCH on a gateway, kept at the telemetry destination on a producer | `actuationPath`, `actuationIface` |
| `/xyz/openbmc_project/telemetry/nst/ingress`   | `com.nvidia.Telemetry.Nst.Ingress`   | gateway (BMC) only | `Address` (string), `Port` (uint16, 9091), `TelemetryProtocol` (enum `Ingress.Protocol`: `UDP`, `TCP`; `UDP`), `ActuationProtocol` (same enum; `TCP`); read-only platform defaults; its presence makes this a gateway Manager                  | `ingressPath`, `ingressIface`     |

The older object `/xyz/openbmc_project/telemetry/nst` with the interface
`com.nvidia.Telemetry.Nst` stays on the bus for one release, deprecated: bmcweb
neither reads nor writes it. Property names are strings; there is no
compile-time dependency on the generated bindings. The objects are read with one
`GetAll` each (`readSettings`): the telemetry object first (its failure is the
404 / 500 of the table below), then the actuation object (every Manager has one;
any failure, the absent-object code included, is 500 with a log,
`actuationObjectError`), then the ingress object, which may be absent (sd-bus
`EBADR`, `objectAbsent`: producer Manager) and is then left out of `Settings`;
any other failure of its is 500. GET composes every endpoint from its own
object: `TelemetryEndpoint` from the telemetry object with the scheme of its
`Transport` (`UDP` -> `udp`, `QUICStream` and `QUICDatagram` -> `quic`),
`ActuationEndpoint` from the actuation object with the scheme of its `Transport`
(`TCP` -> `tcp`, `QUICStream` -> `quic`), straight from the stored values on
both Managers, and `Ingress` from the ingress object with the schemes of
`TelemetryProtocol` and `ActuationProtocol` (`UDP` -> `udp`, `TCP` -> `tcp`)
(`schemeOfTelemetryTransport`, `schemeOfActuationTransport`,
`schemeOfIngressProtocol`, `composeEndpoint`, `renderSettings`). An enumeration
value this build does not know is logged and read as the channel's default
scheme (`udp` for telemetry, `quic` for a gateway's actuation, `tcp` for a
producer's, `udp` / `tcp` for the ingress), so a value this build predates
cannot take the resource down (`schemeOrDefault`). PATCH splits the URIs
(`parseEndpoint`: scheme allow-list and case, IPv4, bracketed IPv6 or RFC 1123
host name `validHostName`, port 1..65535, no user information, path, query or
fragment) and derives each object's `Transport` from the scheme
(`telemetryTransportForScheme`: `udp://` writes `UDP`, `quic://` writes
`QUICStream`; `actuationTransportForScheme`: `quic://` writes `QUICStream`,
`tcp://` writes `TCP`).

### PATCH write order and the endpoint lock

The destinations may change only while both switches are off (decided 19 Nov
2026, the same rule on the BMC and on the HMC): a PATCH that carries
`TelemetryEndpoint` or `ActuationEndpoint` (a new value, the same value, or the
empty string) while the stored `TelemetryEnabled` or `ActuationEnabled` is true
is refused with 400 `PropertyValueConflict` naming the endpoint
(`TelemetryEndpoint` when both are carried) and the switch that is on
(`TelemetryEnabled` when both are), and nothing is written. Turning the switch
off in the same PATCH does not unlock the destinations. The operator flow to
move a collector is therefore three steps, one PATCH each: switches off,
endpoints, switches on. Endpoints and switches in one PATCH are allowed when
both switches are currently off (the normal first enable). A PATCH that only
turns switches off is always accepted (switch-off rule above).

Every requested property is written, one D-Bus `Set` after the other on the
object and interface it belongs to (`Write::dbusPath`, `Write::dbusInterface`),
stopping at the first failure (`writeSettings`). The order is fixed
(`planWrites`) so that no consumer ever observes a switch on with a half-written
destination:

1. `Transport`, `Port`, `Address` on the telemetry object (both switches are off
   when these are written, the lock guarantees it; a clear writes `Address` `""`
   only).
2. `Transport` (gateway Manager only, from the actuation scheme), `Port`,
   `Address` on the actuation object: on a gateway from `ActuationEndpoint`, on
   a producer the host and port of `TelemetryEndpoint` (a clear writes `Address`
   `""` only).
3. `Enabled` on the actuation object (`ActuationEnabled`), as requested.
4. `Enabled` on the telemetry object (`TelemetryEnabled`), as requested, last.

An accepted PATCH answers 200 with no body: the HTTP code means stored. The
producers and the gateway watch the settings object and apply it in the
background; the reply does not wait for a connection and nothing is rolled back
when the destination is unreachable. The applied state is read with a GET, whose
`Status` block is composed from the participants: code = stored, GET `Status` =
applied, the gateway's counters = flowing. 204 was the reply before 22 November
2026; 202 with a task was considered and not taken (the apply completes within
about a second, and `Status` already carries the outcome).

Before anything is written, the `Transport` an endpoint's scheme selects is
checked against its object's `AllowedTransports` (the platform's egress policy,
a list of that object's `Transport` values set by each machine's settings
defaults: telemetry `QUICStream` only on the BMC, `UDP` on the HMC; actuation
`QUICStream` on the BMC, `TCP` on the HMC); a scheme outside the list is 400
`PropertyValueNotInList` naming the scheme, an absent or empty list is no
restriction (older settings objects), and the property is not rendered on GET
(`transportAllowed`, `planWrites`, `renderSettings`). Requested values are
written even when they equal the current ones, so the outcome does not depend on
the snapshot when two writers race (`planWrites`).

The lock is checked against the stored state read at the start of the PATCH and
is not atomic across clients: two PATCHes in flight at the same time, one
turning a switch on and one changing or clearing the destinations, can both be
answered 200 when each read the stored state before the other wrote. The result
is self-consistent (GET and D-Bus agree) but is the state the lock exists to
prevent, for example `TelemetryEnabled` true with no destination, which the
gateway reports as `Enabled`/`Critical`,
`gateway: Failed, InvalidConfiguration`. Sequential requests are always refused
as documented. This is accepted for this release (one operator or one automation
configures a controller); the switch-off rule gets the operator out of the state
in every case. A serialised write path is a later change.

### Replies

| Case                                                                                                                            | Reply                                                                             | Code                                |
| ------------------------------------------------------------------------------------------------------------------------------- | --------------------------------------------------------------------------------- | ----------------------------------- |
| malformed `TelemetryEndpoint`                                                                                                   | 400 `PropertyValueFormatError`                                                    | `handleNstPatch`                    |
| `TelemetryEndpoint` scheme selects a `Transport` outside the telemetry object's `AllowedTransports`                             | 400 `PropertyValueNotInList`, naming the scheme                                   | `planWrites`, transport check       |
| a PATCH that only turns switches off (no endpoint, no switch true)                                                              | 200, no body, whatever is stored                                                  | `planWrites`, switch-off rule       |
| `TelemetryEndpoint` in the request while `TelemetryEnabled` or `ActuationEnabled` is stored true                                | 400 `PropertyValueConflict`, naming `TelemetryEndpoint` and the switch that is on | `planWrites`, lock check            |
| `TelemetryEnabled` true with no destination                                                                                     | 400 `PropertyValueConflict`, naming `TelemetryEnabled` and `TelemetryEndpoint`    | `planWrites`, destination check     |
| `ActuationEndpoint` in the request on a producer Manager (no ingress object)                                                    | 405 `PropertyNotWritable`, naming `ActuationEndpoint`                             | `planWrites`, shape check           |
| `Ingress` in the request, either Manager                                                                                        | 405 `PropertyNotWritable`, naming `Ingress`                                       | `handleNstPatch`                    |
| `SensorManifest` or `KnobManifest` in the request, either Manager                                                               | 405 `PropertyNotWritable`, naming that property                                   | `handleNstPatch`                    |
| a non-string value (number, `null`) for any string property, a non-boolean for a switch; `null` never clears a destination      | 400 `PropertyValueTypeError`, before any shape or lock check                      | `readJsonPatch`                     |
| body `{}`, a JSON array or a bare JSON string                                                                                   | 400 `EmptyJSON` (generic bmcweb reply for a body without properties)              | `readJsonPatch`                     |
| non-JSON text, an empty body, truncated JSON                                                                                    | 400 `MalformedJSON`                                                               | `readJsonPatch`                     |
| `ActuationEnabled` true in the request on a producer Manager, destinations empty or not                                         | 200, no body (no destination check on a producer in this release)                 | `planWrites`                        |
| malformed `ActuationEndpoint`                                                                                                   | 400 `PropertyValueFormatError`                                                    | `planWrites`                        |
| `ActuationEndpoint` scheme selects a `Transport` outside the actuation object's `AllowedTransports`, or `udp://`                | 400 `PropertyValueNotInList`, naming the scheme                                   | `planWrites`, transport check       |
| `ActuationEndpoint` in the request while `TelemetryEnabled` or `ActuationEnabled` is stored true                                | 400 `PropertyValueConflict`, naming `ActuationEndpoint` and the switch that is on | `planWrites`, lock check            |
| effective destinations both configured and different (warning logged); one destination cleared while the other stays configured | 400 `PropertyValueConflict`, naming `ActuationEndpoint` and `TelemetryEndpoint`   | `planWrites`, equal-only check      |
| `ActuationEnabled` true in the request with `ActuationEndpoint` empty or not `quic://` (gateway Manager)                        | 400 `PropertyValueConflict`, naming `ActuationEnabled` and `ActuationEndpoint`    | `planWrites`, actuation check       |
| `ActuationEnabled` true in the request with `TelemetryEndpoint` empty or not `quic://` (gateway)                                | 400 `PropertyValueConflict`, naming `ActuationEnabled` and `TelemetryEndpoint`    | `planWrites`, actuation check       |
| telemetry settings object, its interface or the service absent (`GetAll` fails with EBADR, EHOSTUNREACH or EIO)                 | 404 `ResourceNotFound`                                                            | `handleGetAllError`                 |
| actuation settings object absent or not readable (any `GetAll` failure)                                                         | 500, with a log                                                                   | `actuationObjectError`              |
| ingress settings object absent (`GetAll` fails with EBADR)                                                                      | not an error: producer Manager, the `Ingress` key is absent                       | `readSettings`                      |
| a property set that does not unpack; any other `GetAll` failure                                                                 | 500                                                                               | `readSettings`, `handleGetAllError` |
| unknown `Transport` or `Protocol` value on D-Bus                                                                                | logged, the channel's default scheme is used                                      | `schemeOrDefault`                   |
| nothing to write                                                                                                                | 200, no body                                                                      | `afterGetForPatch`                  |

## Status

`redfish-core/lib/nvidia_nst_status.hpp`, present in every build. The `Status`
block is the one documented NVIDIA addition beyond the NST specification
(section 15.1 lists the configuration properties only): it is additive,
read-only, in the Oem namespace, and a standard `Resource.Status`. It ships
always on because operators reach the controller through Redfish only: without
it, a PATCH that stored its values but could not be applied by a participant
would be invisible, and a daemon restart or a lost collector link would show
nowhere but on D-Bus. Decided 21 Nov 2026. No further property is added to the
NST resource without an explicit decision recorded in the design repository
first.

GET of the NST resource adds the `Status` block composed from every object
implementing `com.nvidia.Telemetry.Nst.Participant` on this Manager. The objects
are found through the object mapper by that interface alone (`GetSubTree` from
`/`, depth 0), any service, any path: the gateway daemon on a BMC, each producer
daemon on an HMC, and any participant service added tomorrow, with no change
here. bmcweb knows no service name, path or role.

The Participant interface has five read-only properties and no method: `Name`
(the daemon's stable short name: `gateway`, `nsmd`, `pldmd`), `Role` (`Gateway`,
`Producer`), `State` (`Stopped`, `Running`, `Failed`), `Reason` (`None`,
`Disabled`, `SettingsNotRead`, `LibraryNotReady`, `InvalidConfiguration`,
`TransportNotAllowed`, `IngressUnavailable`, `LibraryLost`) and `Connected`.
bmcweb reads `Name`, `State`, `Reason` and `Connected`; any other property an
older participant still carries is ignored. The enumeration values arrive as
full names (`com.nvidia.Telemetry.Nst.Participant.State.Running`) and are
matched on their last member, never parsed as text.

The matrix below is bmcweb's table: the PDI supplies the vocabulary (the three
states, the eight reasons, the flag) and nothing else; which Redfish `State`,
`Health` and Condition text a combination of participant states produces is
decided here (`composeStatus`, pure, unit-tested row by row). Every Condition
text is one fixed sentence per PDI `Reason` with the participant's `Name` as its
only argument; no free text from D-Bus reaches Redfish.

### BMC: one participant, the gateway

| Participant object present | PDI `State` | PDI `Reason`           | PDI `Connected` | Redfish `State`      | Redfish `Health` | Condition text                              | Meaning                                                                                                                                                                                      |
| -------------------------- | ----------- | ---------------------- | --------------- | -------------------- | ---------------- | ------------------------------------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| no                         | -           | -                      | -               | `UnavailableOffline` | `Warning`        | none                                        | the gateway daemon is not running (it publishes its object from start)                                                                                                                       |
| listed, no answer          | -           | -                      | -               | `Enabled`            | `Warning`        | `<path segment> (<service>): not answering` | the gateway daemon hangs: its object is on the bus but it does not answer the property read; the label is the last segment of its object path and its service, since no `Name` could be read |
| yes                        | `Stopped`   | `Disabled`             | false           | `Disabled`           | `OK`             | none                                        | streaming is off on this BMC (`TelemetryEnabled` false)                                                                                                                                      |
| yes                        | `Stopped`   | `SettingsNotRead`      | false           | `Starting`           | `OK`             | none                                        | the daemon is up and has not read the settings object yet; settles by itself                                                                                                                 |
| yes                        | `Stopped`   | `LibraryNotReady`      | false           | `Starting`           | `OK`             | none                                        | the daemon is up and the NST library instance is not created yet; settles by itself                                                                                                          |
| yes                        | `Running`   | `None`                 | true            | `Enabled`            | `OK`             | none                                        | ingress bound, egress to the collector up: streaming                                                                                                                                         |
| yes                        | `Running`   | `None`                 | false           | `Enabled`            | `Warning`        | `gateway: Running, not connected`           | ingress bound, egress to the collector not up yet or lost; the gateway retries on its own                                                                                                    |
| yes                        | `Failed`    | `InvalidConfiguration` | false           | `Enabled`            | `Critical`       | `gateway: Failed, InvalidConfiguration`     | the stored configuration is malformed for the gateway; nothing changes until the settings change                                                                                             |
| yes                        | `Failed`    | `TransportNotAllowed`  | false           | `Enabled`            | `Critical`       | `gateway: Failed, TransportNotAllowed`      | the stored `Transport` is outside `AllowedTransports`; change the endpoint                                                                                                                   |
| yes                        | `Failed`    | `IngressUnavailable`   | false           | `Enabled`            | `Critical`       | `gateway: Failed, IngressUnavailable`       | the ingress address and port could not be bound; retried, clears by itself when the bind succeeds                                                                                            |
| yes                        | `Failed`    | `LibraryLost`          | false           | `Enabled`            | `Critical`       | `gateway: Failed, LibraryLost`              | the library instance was lost; a daemon restart is needed                                                                                                                                    |

The gateway starts on either switch: `ActuationEnabled` true alone, with
`TelemetryEnabled` false and `quic://` destinations stored, puts the gateway in
`Running` with `Connected` false until a collector answers, so the BMC shows
`Enabled`/`Warning`, `gateway: Running, not connected`; the `Disabled`/`OK` row
needs both switches off. On the HMC the producers start on `TelemetryEnabled`
only, so the same PATCH leaves the HMC at `Disabled`/`OK`. This difference
between the Managers is known and stays in this release; it is removed in a
follow-up change together with the producer's actuation switch check (Actuation
endpoint rules above).

### HMC: two participants, nsmd and pldmd

| Participant object present     | PDI `State`                  | PDI `Reason`                                                                    | PDI `Connected`        | Redfish `State`      | Redfish `Health` | Condition text                                                               | Meaning                                                                                                                                                                  |
| ------------------------------ | ---------------------------- | ------------------------------------------------------------------------------- | ---------------------- | -------------------- | ---------------- | ---------------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| neither                        | -                            | -                                                                               | -                      | `UnavailableOffline` | `Warning`        | none                                                                         | neither producer daemon is running                                                                                                                                       |
| one (the other daemon is down) | the present one `Running`    | `None`                                                                          | true                   | `Enabled`            | `OK`             | none                                                                         | only the present participant is composed: bmcweb knows no participant names, so a daemon that is down is not missed, it is not seen                                      |
| both, one does not answer      | the other any                | -                                                                               | -                      | `Enabled`            | `Warning`        | `participant (xyz.openbmc_project.NSM): not answering` (or the PLDM service) | that daemon hangs; the other one's `Running`, not connected or `Stopped` state adds its own Condition as in the rows below, a `Failed` one still wins the `Critical` row |
| both                           | both `Stopped`               | both `Disabled`                                                                 | false, false           | `Disabled`           | `OK`             | none                                                                         | streaming is off on this HMC (`TelemetryEnabled` false)                                                                                                                  |
| both                           | both `Stopped`               | any `SettingsNotRead` or `LibraryNotReady` (the other may be `Disabled`)        | false, false           | `Starting`           | `OK`             | none                                                                         | the daemons are up and not settled yet; settles by itself                                                                                                                |
| both                           | both `Running`               | `None`, `None`                                                                  | true, true             | `Enabled`            | `OK`             | none                                                                         | both producers send to the gateway ingress: streaming                                                                                                                    |
| both                           | both `Running`               | `None`, `None`                                                                  | one false              | `Enabled`            | `Warning`        | `<Name>: Running, not connected` for that producer                           | that producer's sends to the gateway ingress fail; it retries on its own                                                                                                 |
| both                           | both `Running`               | `None`, `None`                                                                  | false, false           | `Enabled`            | `Warning`        | `nsmd: Running, not connected`, `pldmd: Running, not connected`              | the gateway ingress is not reachable from the HMC; both retry                                                                                                            |
| both                           | one `Running`, one `Stopped` | the `Stopped` one `Disabled`, `SettingsNotRead` or `LibraryNotReady`            | the `Running` one true | `Enabled`            | `Warning`        | `<Name>: Stopped, <Reason>` for the `Stopped` one                            | one producer streams, the other has not started                                                                                                                          |
| both                           | one `Failed`, the other any  | the `Failed` one `InvalidConfiguration`, `TransportNotAllowed` or `LibraryLost` | -                      | `Enabled`            | `Critical`       | `<Name>: Failed, <Reason>` for the `Failed` one                              | that producer cannot apply the stored configuration; the other one's state adds no Condition                                                                             |
| both                           | both `Failed`                | for example `TransportNotAllowed`, `TransportNotAllowed`                        | false, false           | `Enabled`            | `Critical`       | `nsmd: Failed, TransportNotAllowed`, `pldmd: Failed, TransportNotAllowed`    | the stored `Transport` is unusable by the producers (QUICStream on an HMC: UDP only)                                                                                     |

`IngressUnavailable` is never reported by a producer. A participant the mapper
listed whose property read fails is the signature of a hung daemon and is never
left out: it is the `not answering` row (logged as well). The all-`Stopped` rows
apply only when every listed participant answered.

### Precedence

The rows are decided in this order; the first that matches wins:

1. no participant object found: `UnavailableOffline` / `Warning`, no Condition
2. any participant `Failed`: `Enabled` / `Critical`, one Condition per `Failed`
   participant (`<Name>: Failed, <Reason>`)
3. any listed participant that did not answer: `Enabled` / `Warning`, one
   Condition per such participant (`<label>: not answering`; the label is the
   `Name` when one was read, else the last segment of the object path with the
   service in parentheses), plus the Conditions of row 4 for the participants
   that did answer
4. any `Running` participant with `Connected` false, or `Running` and `Stopped`
   mixed: `Enabled` / `Warning`, one Condition per such participant
   (`<Name>: Running, not connected`, `<Name>: Stopped, <Reason>`)
5. all `Running` and `Connected`: `Enabled` / `OK`
6. all `Stopped` and every `Reason` `Disabled`: `Disabled` / `OK`
7. all `Stopped` and any `Reason` `SettingsNotRead` or `LibraryNotReady`:
   `Starting` / `OK`

A `State` this build does not know counts as `Failed`. All `Stopped` with a
`Reason` the PDI does not give to a `Stopped` participant is not hidden:
`Disabled` / `Warning` with one Condition per such participant
(`<Name>: Stopped, <Reason>`). `StandbyOffline` is not used.

Every Condition carries `MessageId`
(`ResourceEvent.1.3.ResourceStatusChangedWarning` or `...Critical`), `Severity`
(`Warning` or `Critical`) and `Message` (the text above). Three sample GET
bodies (the `Status` member only; the configuration properties are unchanged
beside it). Healthy, BMC with the gateway connected:

```json
"Status": { "State": "Enabled", "Health": "OK", "Conditions": [] }
```

Gateway enabled while the collector is still unreachable:

```json
"Status": {
  "State": "Enabled",
  "Health": "Warning",
  "Conditions": [
    {
      "MessageId": "ResourceEvent.1.3.ResourceStatusChangedWarning",
      "Severity": "Warning",
      "Message": "gateway: Running, not connected"
    }
  ]
}
```

HMC with a stored `Transport` the producers cannot use (nsmd and pldmd both
`Failed`):

```json
"Status": {
  "State": "Enabled",
  "Health": "Critical",
  "Conditions": [
    {
      "MessageId": "ResourceEvent.1.3.ResourceStatusChangedCritical",
      "Severity": "Critical",
      "Message": "nsmd: Failed, TransportNotAllowed"
    },
    {
      "MessageId": "ResourceEvent.1.3.ResourceStatusChangedCritical",
      "Severity": "Critical",
      "Message": "pldmd: Failed, TransportNotAllowed"
    }
  ]
}
```

PATCH writes the settings objects only (store-and-reconcile is the source of
truth and the reboot path; the 200 with no body means stored). bmcweb calls
nothing on the participants: they watch the settings objects and act on every
change on their own, and the next GET shows how far they got. bmcweb reads D-Bus
on its own controller only; the HMC's producers are read by the HMC's own bmcweb
when the HMC resource is read (directly or through the BMC's aggregation). The
operator flow is: BMC PATCH, read `Status`, HMC PATCH, read `Status`.

The contract a new participant service implements, with no bmcweb change: watch
the telemetry and actuation settings objects and apply them at start and on
every change; publish exactly one object with
`com.nvidia.Telemetry.Nst.Participant` on its own service (any path) as soon as
the daemon starts (`Stopped`, `Reason` `LibraryNotReady` or `SettingsNotRead`,
with your `Name`); report through the five properties only. The order in which
participants appear, answer or are listed by the mapper does not matter to the
composition.

The CSDL copy (`NvidiaNST_v1.xml`) declares the specification properties,
`ActuationEndpoint` and the `Ingress` complex type among them, and `Status`,
declared in `NvidiaNST.v1_0_0` and inherited by `NvidiaNST.v1_1_0`, which adds
`ClientCertificates` and the two manifest links. The CSDL text describes
separate connections for unequal endpoints; the equal-only rule above is the
bmcweb restriction of this release.

## Client certificates

With the meson option `nvidia-nst-client-certificates` (disabled by default;
enabled on the BMC that hosts the NST gateway, never on an HMC, which the
specification forbids to expose an NST client certificate collection), the
resource links `ClientCertificates`: the certificate the NST gateway presents
when NST Edge requires mutual TLS (NST specification, Certificate Management).
The link is there in both TLS postures; an empty collection, the factory
default, is server authentication. A PATCH that names `ClientCertificates` is
`PropertyNotWritable`.

- GET `/redfish/v1/Managers/<id>/Oem/Nvidia/NST/ClientCertificates`: the
  `CertificateCollection`, `@Redfish.SupportedCertificates` `["PEM"]`, at most
  one member.
- POST to the collection with `CertificateString` and `CertificateType` `PEM`:
  the member, with a `Location` header; 409 `ResourceAlreadyExists` when a
  certificate is installed; 400 when it does not match the key the BMC holds.
- GET `.../ClientCertificates/<n>`: the `Certificate` with issuer, subject,
  validity and key usage; never the private key.
- DELETE `.../ClientCertificates/<n>`: 204; the gateway reconnects without a
  client certificate.

The CertificateService actions take the collection and its member: `GenerateCSR`
with `CertificateCollection` set to the collection makes the certificate manager
generate the key on the BMC and returns `CSRString` (`KeyPairAlgorithm` `EC` or
`RSA`, as for the other collections; the CA trust collection is refused as a CSR
target); `ReplaceCertificate` with `CertificateUri` set to a member replaces it;
`CertificateLocations` lists the member. The store is the certificate manager's
client store `xyz.openbmc_project.Certs.Manager.Client.NstClient` at
`/xyz/openbmc_project/certs/client/nstClient` (instance `nvidiaNstClient`),
which keeps the certificate with its key and accepts an install only when the
certificate matches that key. The gateway reads the store file and applies an
install, replace or delete at once: it reconnects with the new certificate,
without a service restart, as it does for a trust store change. Handlers in
`redfish-core/lib/nvidia_nst_client_certificates.hpp`, the CertificateService
mappings in `redfish-core/lib/nvidia_certificate_service.hpp`, tests in
`test/redfish-core/lib/nvidia_nst_client_certificates_test.cpp` and
`nvidia_certificate_service_test.cpp`.

## The manifest views

The specification defines a Sensor Manifest and a Knob Manifest endpoint under
the NST resource (release 1.5.1 sections 15.4 and 15.5; sections 15.3 and 15.4
in release 1.5), both marked "draft and not required to be implemented in the
initial release". They are served here as read-only views, composed on every GET
from two sources (`namespace nvidia_nst_manifest`):

- one D-Bus object per registered device, published by the producer that owns
  the device (nsmd, pldmd) on its own service at
  `/xyz/openbmc_project/telemetry/nst/devices/<urn>`, interface
  `com.nvidia.Telemetry.Nst.Device`. bmcweb assumes neither a service name nor a
  path: it asks the mapper for every object implementing the interface with one
  `GetSubTree` from `/`, depth 0 (`getManifest`), takes one entry per (service,
  path) pair of the answer (`deviceObjectsOf`), and reads each with one `GetAll`
  of the `Device` interface (`afterDeviceSubTree`, `unpackDevice`). The objects
  of all producers form one device list.
- the static sensor manifest
  `/usr/share/nst/schemas/sensor-manifest.static.json` (`staticManifestPath`),
  which the schema database build of nvidia-tal installs beside the compiled
  database. It is read with `std::ifstream` into a string and parsed with
  `nlohmann::json::parse` (`loadStaticManifest`), because bmcweb builds nlohmann
  without iostream input. When the file is missing the sensor view serves sensor
  ids without names, types or periods and logs a warning (`Collect::finish`).
  Nothing in the file is compared with the devices; its `Revision` and `IanaId`
  and the `Description` and `Status` of a sensor row are not read.

| `com.nvidia.Telemetry.Nst.Device` property | Type    | Used for                                                             |
| ------------------------------------------ | ------- | -------------------------------------------------------------------- |
| `SchemaId`                                 | `u`     | `Devices[].SchemaId`; selects the `DeviceSchemas` entry and the rows |
| `DeviceUUIDv8`                             | `s`     | `Devices[].Id`; `Knobs[].DeviceUUIDv8`; sort key                     |
| `DeviceId`                                 | `s`     | `Knobs[].DeviceId`                                                   |
| `SensorIds`                                | `ai`    | the rows of `Devices[].Sensors`                                      |
| `SensorPeriods`                            | `a(iu)` | `Periodms` of a row: sensor id and the period its producer states    |
| `Knobs`                                    | `a(su)` | one `Knobs[]` entry per element: knob type and locator index         |

The bodies follow the example bodies of release 1.5.1 of the specification.
`SensorManifest` (`composeSensorManifest`) carries three arrays:

- `SensorTypes`: every sensor type of the file, as `Id`, `Unit`, `Type`,
  `DataType`, `Description`, `Metadata`.
- `DeviceSchemas`: every schema a present device uses, as `Id`, `Name`,
  `Version`, `Type`, `Manufacturer`, `Model`, `HWRevision`. `Id` is always
  there; each other member is served only when the file has a value for it (the
  specification's schema database marks them as not required), never as an empty
  string. A schema the file does not know is listed with its `Id` alone, so
  every `SchemaId` a device names has its row.
- `Devices`: one entry per `DeviceUUIDv8`, as `Id` (the UUID), `SchemaId` and
  `Sensors`, the rows its `SensorIds` select, each as `SensorId`,
  `SensorTypeId`, `Periodms`, `Name`, `Enabled`. An id missing from the file is
  listed with `SensorId` and `Enabled` only, so a mismatch shows. `Enabled` is
  always true: a producer lists the sensors it streams now. `Periodms` is the
  period the producer states for the sensor in `SensorPeriods`, in milliseconds:
  how often it updates that sensor. When the producer states none (no
  `SensorPeriods` property, no entry for the sensor, or an entry with 0),
  `Periodms` is the default of the file: its integer from 0 to the largest
  signed 64-bit value; a missing, negative or larger value, or another type, is
  served as 0 (`periodOf`). Of several objects with one `DeviceUUIDv8` that
  state a period for the same sensor, the first stated period is served.

`KnobManifest` (`composeKnobManifest`) carries `Knobs`, one entry per announced
knob with `Type`, `DeviceUUIDv8`, `DeviceId` and `Index`. `Type` is the string
the producer published, unchanged (`GPUPower`, `CPUPower`); nothing in bmcweb
maps or checks it. `Index` is left out when the producer announced 4294967295,
the value of a locator without an index.

Every array has a fixed order, so the body, and with it the ETag, is the same on
every GET while nothing changes and does not depend on which service answered
first: `SensorTypes` and `DeviceSchemas` by `Id` (numeric identifiers in numeric
order, `idLess`), `Devices` by `Id`, `Sensors` by `SensorId`, and all `Knobs`
together by `DeviceUUIDv8`, then `Type`, then `Index`, then `DeviceId`, whatever
the order of a `Knobs` property and however the knobs of one device are spread
over objects. Objects that carry the same `DeviceUUIDv8` form one `Devices`
entry, and a sensor id several of them list is one row.

An object whose `DeviceUUIDv8` is empty or not published is left out of both
views (`dropDevicesWithoutUuid`, a debug log names its service and path): it has
no identity a client could use, and it appears once its producer has published
the identifier. Neither body carries a service name or an object path, and
neither carries a member the specification does not define; `@odata.id`,
`@odata.type`, `Id` and `Name` are the members every Redfish resource has.

Before any device lookup the route handler (`nvidia_nst::handleManifestGet`)
looks up the NST telemetry settings object, as the NST resource needs it:
without it both views are 404 (`ResourceNotFound`), and another failure of that
lookup is 500 (`afterManifestNstLookup`).

The ETag is the one bmcweb computes from the body of every successful GET; no
separate manifest version is kept. No device object is an empty view, not an
error: the mapper's own not-found answer or an empty subtree
(`afterDeviceSubTree`, through `getSubTreeReportNotFound`). Any other failure of
the lookup is 500, an sd-bus EIO included, so a mapper failure is never served
as an empty manifest. A failed `GetAll` on any device object is 500, and so is
one of the six properties served with another type than the interface defines
(`afterDeviceProperties`, `unpackDevice`); a property that is absent keeps its
default. No producer serializes JSON, and the views add no D-Bus interface;
`DbusVariantType` gains the two alternatives the `Device` properties need (`ai`,
`a(su)`).

## Not in this change

### NVIDIA additions kept off Redfish

The D-Bus `Transport` enum has three values, `UDP`, `QUICStream` and
`QUICDatagram` on the telemetry object; the specification's `quic://` scheme
cannot say which QUIC profile is meant. An earlier revision of this change
exposed a `TransportProfile` property for that; it was taken out before the
first delivery (decision above). Consequences: a `quic://` endpoint written
through Redfish always selects `QUICStream`, also when the D-Bus property
currently holds `QUICDatagram`; `QUICDatagram` is reachable only by setting the
telemetry object's `Transport` on D-Bus directly, and the NST gateway derives
its egress transport the same way (scheme decides, `Transport` only selects the
datagram profile). The addition, the status view and the Manager link are
recorded as candidates for the specification in the design repo,
`docs/design/ZAPP_REDFISH_ADDITIONS.md`.

### Separate actuation connection

Separate actuation QUIC connections are not supported in this release: the two
destinations are kept equal by the Redfish layer (host and port), and share one
QUIC connection. The gateway will announce the capability on its `Participant`
object when it is supported; the equal-only checks in `planWrites` are then
revisited. No `Role` or capability property is added to the resource or to the
settings objects for it.

### Also not in this change

- A Redfish counters view: stays on D-Bus
  (`xyz.openbmc_project.Telemetry.NstGateway`); the `Status` block above is the
  only read-out on Redfish.
- Subscription (specification 1.5.1 section 15.3, draft).
- The schema of the manifest views in the dgx/redfish schema pack: the
  `SensorManifest` and `KnobManifest` entity types and their mockup objects are
  proposed in dgx/redfish!1778, and so are the two links in the
  `NvidiaNST.v1_1_0` block. The CSDL added here is the file of that proposal, so
  `scripts/update_nvidia_schemas.py` reproduces it once the proposal is merged
  and `scripts/nvidia_schema_version` is moved to it.
- The dgx/redfish schema pack carries `NvidiaNST_v1.xml` and the mockup objects
  `Managers/<id>/Oem/Nvidia/NST/index.json` for the VR NVL72 BMC and HMC
  (dgx/redfish!1755, merged on dgx/redfish develop as dbc89840, 1 December 2026,
  schema `NvidiaNST.v1_0_0`).
  `redfish-core/schema/oem/nvidia/csdl/NvidiaNST_v1.xml` here is a
  byte-identical copy of the merged file, so that the next run of
  `scripts/update_nvidia_schemas.py`, which rebuilds the directory from
  dgx/redfish at the revision in `scripts/nvidia_schema_version`, reproduces it
  unchanged once that revision is moved to dbc89840 or later (that move brings
  the other schemas merged since the current revision and is a change of its
  own, not part of this one). The copy declares `ActuationEndpoint` and
  `Ingress`, which bmcweb serves as described above, and not `Status`, which it
  also serves.
- A `nvidia-oem-properties` guard on the routes: `requestRoutesNvidiaNst` is
  registered unconditionally (`requestRoutesNvidia`,
  `redfish-core/src/redfish_nvidia.cpp`) while the CSDL is installed only with
  that option (`schema/oem/nvidia/meson.build`).

## How to review this change

### Commits, in order

| #   | Commit                                                                    | Files                                                                                                                                                                                                                                                                                                                                                                         | Tests in the commit                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                        | Evidence                                                                                                                                                                                                                                               |
| --- | ------------------------------------------------------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| 1   | `redfish: Oem/Nvidia/NST configuration resource on the Manager`           | `redfish-core/lib/nvidia_nst.hpp` (resource part), `schema/oem/nvidia/csdl/NvidiaNST_v1.xml`, `schema/oem/nvidia/meson.build`, `redfish-core/src/redfish_nvidia.cpp`, `test/redfish-core/lib/nvidia_nst_test.cpp`, `test/meson.build`, this document                                                                                                                          | `NvidiaNstEndpoint.*` (parse and compose, host forms, port defaults), `NvidiaNstTransport.Mapping`, `NvidiaNstRender.*`, `NvidiaNstPlan.*` (write order and replies), `NvidiaNstPatch.TransportProfileIsAnUnknownProperty`                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                 | openbmc-build-scripts unit-test CI (format, werror build, clang-tidy, unit tests); CTL-27 (HMC resource read and written through `Managers/HGX_BMC_0`) PASS in FEED10_clean on the clean image pair (BMC job 13333, HMC job 13335, 15 to 16 Nov 2026)  |
| 2   | `redfish: enforce AllowedTransports on the NST TelemetryEndpoint`         | `nvidia_nst.hpp` (`Settings`, `unpackSettings`, `planWrites`), `nvidia_nst_test.cpp`, this document                                                                                                                                                                                                                                                                           | `NvidiaNstPlan.AllowedTransportsRejectsASchemeOutsideThePolicy`, `AllowedTransportsAcceptsASchemeInThePolicy`, `AllowedTransportsAbsentOrEmptyMeansNoRestriction`                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                          | unit tests run natively on the development host; bench proof pending (PATCH udp:// on the BMC policy is 400, quic:// is 204)                                                                                                                           |
| 3   | `redfish: NST settings interface is com.nvidia.Telemetry.Nst`             | `nvidia_nst.hpp` (`settingsIface`, `Transport` enumeration prefix), `nvidia_nst_test.cpp`, this document                                                                                                                                                                                                                                                                      | the enumeration prefix in the render tests (the interface was superseded by the three objects of commit 7)                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                 | follows dgx/bmc/phosphor-dbus-interfaces!1948; unit tests run natively on the development host                                                                                                                                                         |
| 4   | `redfish: lock the NST TelemetryEndpoint while a switch is on`            | `nvidia_nst.hpp` (`planWrites`, header comment), `nvidia_nst_test.cpp`, this document                                                                                                                                                                                                                                                                                         | `NvidiaNstPlan.DestinationChangeWhileStreamingIsRefused`, `DestinationChangeWhileActuationOnIsRefused`, `DestinationChangeWhileDisabledIsStored`, `DisableAndClearAreSeparatePatches`, `EndpointAndBothSwitchesInOnePatchWithBothOff`; `EnableWritesDestinationBeforeEnabled`, `EnableWithoutDestinationIsRejected`, `RequestedValuesAreWrittenEvenWhenUnchanged` updated to the fixed order                                                                                                                                                                                                                                                                                                                                                                                                                                                                               | bench Docker CI (format, werror build, unit tests) green, 20 Nov 2026; bench proof pending (suite CTL-29, CTL-30, CTL-31 with `ENDPOINT_LOCKED=1`)                                                                                                     |
| 5   | `redfish: NST Status from the participants`                               | `nvidia_nst_status.hpp`, `nvidia_nst_status_test.cpp`, `test/meson.build`, `NvidiaNST_v1.xml` (`Status`), `nvidia_nst.hpp` (GET adds `Status`), this document                                                                                                                                                                                                                 | `nvidia_nst_status_test.cpp`: discovery, unpacking (enumerations with and without the dotted prefix; only the five properties are read), the fixed Condition texts, one test per row of the composition table (one Condition per Failed, per Stopped, per unconnected)                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                     | bench Docker CI of 21 Nov 2026 (format checks, `-Dwerror=true` build, clang-tidy, every test binary)                                                                                                                                                   |
| 6   | `redfish: NST PATCH answers 200 with no body; 204 retired`                | `nvidia_nst.hpp` (`replyStored`, `writeSettings`, `afterGetForPatch`, header comment), `nvidia_nst_test.cpp`, this document                                                                                                                                                                                                                                                   | the reply rules in `Replies` and `Status`; `NvidiaNstReply.StoredIsOkWithoutABody`                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                         |                                                                                                                                                                                                                                                        |
| 7   | `redfish: NST telemetry, actuation and ingress settings objects per 15.1` | `nvidia_nst.hpp` (`Telemetry`, `Actuation`, `Ingress`, `Settings`, `unpackTelemetry`, `unpackActuation`, `unpackIngress`, `schemeOf*`, `*TransportForScheme`, `schemeOrDefault`, `renderSettings`, `readSettings`, `actuationObjectError`, `Write`, `PatchRequest`, `transportAllowed`, `planWrites`, `handleNstPatch`, header comment), `nvidia_nst_test.cpp`, this document | `NvidiaNstShape.FollowsTheIngressObject`, `NvidiaNstRender.Gateway*`, `IngressSchemesFollowTheProtocolProperties`, `ProducerRendersTheStoredActuationObject`, `UnpackReadsTheThreeObjects`, `UnknownTransportFallsBackToTheChannelDefault`, `NvidiaNstGetAllError.AbsentIngressObjectMeansProducer`, `AbsentActuationObjectIs500`, `NvidiaNstPlan.ActuationEndpoint*`, `TelemetryWriteKeepsTheDestinationsEqual`, `ClearingOneDestinationAloneIsRefused`, `StoredDifferenceDoesNotLockTheSwitchesOff`, `SwitchOffOnlyIsAlwaysAccepted`, `ActuationOn*`, `ProducerRefusesActuationEndpointWrite`, `ProducerTelemetryEndpointMovesTheActuationObject`, `SwitchingOffWorksWithAnEmptyActuationDestination`, `NvidiaNstPatch.IngressIsAKnownReadOnlyProperty`; the write-order expectations of the earlier `NvidiaNstPlan.*` cases now include the producer's actuation object | unit tests run natively on the development host (53 cases, 31 before); bench proof pending (BMC GET shows `ActuationEndpoint` and `Ingress` from the three objects, HMC GET shows the `tcp://` actuation object following a `TelemetryEndpoint` PATCH) |
| 8   | `redfish: NST SensorManifest and KnobManifest views on the Manager`       | `nvidia_nst_manifest.hpp`, `nvidia_nst.hpp` (the two routes), `NvidiaNST_v1.xml` (two entity types, `Map`, `Knob`, `KnobType`), `include/dbus_utility.hpp` (two variant alternatives), `generated/enums/nvidia_nst.hpp` (generated from `KnobType`, not used), `nvidia_nst_manifest_test.cpp`, `test/meson.build`, this document                                              | `NvidiaNstManifestCompose.*` (rows joined from ids, only the specified members, device schema members without a value left out, fixed order, empty inputs, missing file, knob type unchanged, `Index` left out), `NvidiaNstManifestStatic.AbsentFileIsAnEmptyObject`, `NvidiaNstManifestCollect.*` (one list from every service and path, the five properties unpacked, bodies independent of service and path, resource members)                                                                                                                                                                                                                                                                                                                                                                                                                                          | unit-test CI in the develop CI image, 2 December 2026 (format checks, `-Dwerror=true` build, every test binary, clang-tidy, ASan/UBSan test run, coverage, `run-ci`); not yet read on a system whose producers publish the device objects              |
| 9   | `redfish: link the NST manifest views from the NST resource`              | `nvidia_nst.hpp` (`renderSettings`, `afterManifestNstLookup`, `handleManifestGet`, the two routes, the two links read-only in `handleNstPatch`), `nvidia_nst_manifest.hpp` (`getManifest`), `NvidiaNST_v1.xml` (the two links in `NvidiaNST.v1_1_0`), `nvidia_nst_test.cpp`, this document                                                                                    | `NvidiaNstRender.LinksTheManifestViews`, `NvidiaNstManifestGet.*` (no settings object or an empty answer is 404, another lookup failure is 500), `NvidiaNstPatch.ManifestLinksAreKnownReadOnlyProperties`; `NvidiaNstRender.ComposesUrisFromTypedSettings` expects `v1_1_0`                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                | unit-test CI; not yet read on a system                                                                                                                                                                                                                 |

### Rule to test

| Rule                                                                                                                                                                                                                                                                                                                                                                                                      | Test (`test/redfish-core/lib/nvidia_nst_test.cpp`)                                                                                                             |
| --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| scheme list and case; omitted port takes the specification default; port 1..65535                                                                                                                                                                                                                                                                                                                         | `ParseUdpAndQuicWithPort`, `OmittedPortTakesSpecificationDefault`, `SchemeIsCaseInsensitiveAndRestricted`, `PortEdgeCases`                                     |
| host forms: IPv4, bracketed IPv6, RFC 1123 name; user information, path, query, fragment refused                                                                                                                                                                                                                                                                                                          | `HostForms`, `HostNameLimits`                                                                                                                                  |
| compose is the inverse of parse                                                                                                                                                                                                                                                                                                                                                                           | `Compose`, `ComposeParseRoundTrip`                                                                                                                             |
| D-Bus `Transport` to scheme; the scheme decides the `Transport` written (udp -> UDP, quic -> QUICStream)                                                                                                                                                                                                                                                                                                  | `NvidiaNstTransport.Mapping`, `NvidiaNstPlan.QuicEndpointSelectsTheStreamProfile`                                                                              |
| GET body from the typed settings; an unknown `Transport` or `Protocol` value is logged and read as the channel's default scheme                                                                                                                                                                                                                                                                           | `ComposesUrisFromTypedSettings`, `DefaultsRenderEmptyEndpoint`, `UnknownTransportFallsBackToTheChannelDefault`                                                 |
| destination (telemetry object, then the producer's actuation object) before `Enabled` when enabling; disable and clear are separate PATCHes                                                                                                                                                                                                                                                               | `EnableWritesDestinationBeforeEnabled`, `DisableAndClearAreSeparatePatches`, `EnableWithExistingDestinationWritesOnlyEnabled`                                  |
| a destination change while either switch is on is 400 `PropertyValueConflict` naming the switch, nothing written; with both off it is stored                                                                                                                                                                                                                                                              | `DestinationChangeWhileStreamingIsRefused`, `DestinationChangeWhileActuationOnIsRefused`, `DestinationChangeWhileDisabledIsStored`                             |
| enable without a destination is 400 naming `TelemetryEnabled`                                                                                                                                                                                                                                                                                                                                             | `EnableWithoutDestinationIsRejected`                                                                                                                           |
| a PATCH with a property outside the specification (for example `TransportProfile`) is `PropertyUnknown`, 400                                                                                                                                                                                                                                                                                              | `NvidiaNstPatch.TransportProfileIsAnUnknownProperty`                                                                                                           |
| a telemetry settings object, interface or service that is not there is 404; any other `GetAll` failure is 500; an absent actuation object is 500, never 404; an absent ingress object is a producer Manager                                                                                                                                                                                               | `NvidiaNstGetAllError.AbsentObjectInterfaceOrServiceIs404`, `OtherFailuresAre500`, `AbsentActuationObjectIs500`, `AbsentIngressObjectMeansProducer`            |
| `ActuationEnabled` is written as `Enabled` on the actuation object; endpoint and both switches in one PATCH with both off write the telemetry destination, the producer's actuation destination, actuation `Enabled`, telemetry `Enabled`                                                                                                                                                                 | `ActuationEnabledIsWrittenOnTheActuationObject`, `EndpointAndBothSwitchesInOnePatchWithBothOff`                                                                |
| requested values are written even when unchanged                                                                                                                                                                                                                                                                                                                                                          | `RequestedValuesAreWrittenEvenWhenUnchanged`                                                                                                                   |
| a scheme whose `Transport` is outside the telemetry object's `AllowedTransports` is 400 before any write; absent or empty list is no restriction                                                                                                                                                                                                                                                          | `AllowedTransportsRejectsASchemeOutsideThePolicy`, `AllowedTransportsAcceptsASchemeInThePolicy`, `AllowedTransportsAbsentOrEmptyMeansNoRestriction`            |
| an accepted PATCH answers 200 with no body (the code means stored; the applied state is read with a GET); the lock refuses a change and a clear while a switch is on with nothing written                                                                                                                                                                                                                 | `NvidiaNstReply.StoredIsOkWithoutABody`, `NvidiaNstPlan.EndpointLockedWhileASwitchIsOnWritesNothing`                                                           |
| the shape follows the ingress object alone: absent is a producer Manager (`ActuationEndpoint` read-only, no `Ingress`), present is a gateway Manager (`ActuationEndpoint` writable, `Ingress` rendered); the policies change nothing; the three property sets unpack by name                                                                                                                              | `NvidiaNstShape.FollowsTheIngressObject`, `NvidiaNstRender.UnpackReadsTheThreeObjects`                                                                         |
| GET on a gateway Manager: `Name`, `ActuationEndpoint` `quic://` from the actuation object (empty when `Address` is), `Ingress` with the schemes of `TelemetryProtocol` and `ActuationProtocol` (unknown value falls back to `udp` / `tcp`)                                                                                                                                                                | `NvidiaNstRender.GatewayComposesActuationEndpointAndIngress`, `GatewayWithoutActuationDestinationRendersEmpty`, `IngressSchemesFollowTheProtocolProperties`    |
| GET on a producer Manager: `Name`, `ActuationEndpoint` `tcp://` straight from the stored actuation object (not derived from the telemetry object), no `Ingress`; each object's enumeration maps to its own schemes                                                                                                                                                                                        | `NvidiaNstRender.ProducerRendersTheStoredActuationObject`, `DefaultsRenderEmptyEndpoint`, `NvidiaNstTransport.Mapping`                                         |
| `ActuationEndpoint` equal to `TelemetryEndpoint` (with and without the omitted port) is stored as `Transport`, `Port`, `Address` on the actuation object; a different host or port is 400 `PropertyValueConflict`                                                                                                                                                                                         | `NvidiaNstPlan.ActuationEndpointEqualToTelemetryIsStored`, `ActuationEndpointDifferentHostOrPortIsRefused`                                                     |
| the destinations are kept equal on every PATCH: a telemetry change leaving the actuation destination different is refused, moving both in one PATCH is stored; clearing one destination while the other stays configured is refused either way round, both cleared is stored; a stored difference refuses a switch coming on, but never a switch-off PATCH, and the endpoints are repairable in one PATCH | `NvidiaNstPlan.TelemetryWriteKeepsTheDestinationsEqual`, `ClearingOneDestinationAloneIsRefused`, `StoredDifferenceDoesNotLockTheSwitchesOff`                   |
| a PATCH that only turns switches off is always accepted, whatever is stored; an empty PATCH writes nothing; a switch coming on is not a switch-off PATCH                                                                                                                                                                                                                                                  | `NvidiaNstPlan.SwitchOffOnlyIsAlwaysAccepted`                                                                                                                  |
| `ActuationEndpoint` scheme selects an actuation `Transport` that must be in the actuation object's `AllowedTransports` (`udp://`, and `tcp://` outside the list, named in `PropertyValueNotInList`; anything else `PropertyValueFormatError`); `tcp://` is stored as `TCP` where the policy allows it                                                                                                     | `NvidiaNstPlan.ActuationEndpointSchemeFollowsTheActuationPolicy`                                                                                               |
| `ActuationEnabled` true needs a non-empty `quic://` `ActuationEndpoint` and a non-empty `quic://` `TelemetryEndpoint`; switching off works with an empty actuation destination                                                                                                                                                                                                                            | `NvidiaNstPlan.ActuationOnWithEmptyActuationEndpointIsRefused`, `ActuationOnWithTelemetryNotQuicIsRefused`, `SwitchingOffWorksWithAnEmptyActuationDestination` |
| `ActuationEndpoint` on a producer Manager, and `Ingress` on either, are `PropertyNotWritable`; `Ingress` is read as a known property by `readJsonPatch`                                                                                                                                                                                                                                                   | `NvidiaNstPlan.ProducerRefusesActuationEndpointWrite`, `NvidiaNstPatch.IngressIsAKnownReadOnlyProperty`                                                        |
| on a producer a `TelemetryEndpoint` write also writes the actuation object's `Port` and `Address` to the same host and port (`Transport` untouched); a clear empties both; the telemetry policy alone is checked; the lock covers the pair                                                                                                                                                                | `NvidiaNstPlan.ProducerTelemetryEndpointMovesTheActuationObject`                                                                                               |
| the lock applies to `ActuationEndpoint` (same value, clear, switching off in the same PATCH); full write order telemetry `Transport`, `Port`, `Address`, actuation `Transport`, `Port`, `Address`, actuation `Enabled`, telemetry `Enabled`                                                                                                                                                               | `NvidiaNstPlan.ActuationEndpointLockedWhileASwitchIsOn`, `ActuationOnWithTelemetryNotQuicIsRefused`                                                            |
| manifest rows joined from ids; an unknown id listed with the id only; no member outside the specification; a device schema member without a value is left out; every array in a fixed order whatever the order of the devices; empty inputs; a missing static manifest serves ids only; the knob type string is served unchanged; `Index` left out for a locator without an index                         | `NvidiaNstManifestCompose.*`, `NvidiaNstManifestStatic.AbsentFileIsAnEmptyObject` (`nvidia_nst_manifest_test.cpp`)                                             |
| device objects of every service and path form one list, one entry per owner; the six `Device` properties are unpacked by name and type; the bodies do not depend on service, path or answer order                                                                                                                                                                                                         | `NvidiaNstManifestCollect.*` (`nvidia_nst_manifest_test.cpp`)                                                                                                  |
| the lookup: the mapper's not-found and an answer without an object are an empty view; any other lookup failure (EIO, EACCES, EHOSTUNREACH, ETIMEDOUT) is 500 without a view; a `Device` property of another type and a failed `GetAll` are 500, also after a well-formed reply of another object; properties of the defined types are served                                                              | `NvidiaNstManifestLookup.*` (`nvidia_nst_manifest_test.cpp`)                                                                                                   |
| a schema the file does not know is the `Id` alone; a period outside 0 to the largest signed 64-bit value is served as 0; the knobs of one device in several objects are one order; an object without a `DeviceUUIDv8` is left out of both views                                                                                                                                                           | the `NvidiaNstManifestCompose` and `NvidiaNstManifestCollect` cases named after these rules (`nvidia_nst_manifest_test.cpp`)                                   |
| the NST resource is `NvidiaNST.v1_1_0` and links `SensorManifest` and `KnobManifest` of its own Manager; without the NST telemetry settings object both views are 404, another failure of that lookup is 500; a PATCH of either link is `PropertyNotWritable`                                                                                                                                             | `NvidiaNstRender.LinksTheManifestViews`, `NvidiaNstManifestGet.*`, `NvidiaNstPatch.ManifestLinksAreKnownReadOnlyProperties`                                    |

The D-Bus round trips (the three `GetAll` of `readSettings`, sequential `Set` on
the two writable objects) are not unit tested; they are covered by the bench
suite rows above (CTL-27 reads and writes the HMC resource through
`Managers/HGX_BMC_0`). The round trips of the manifest views (the mapper
subtree, one `GetAll` per device object, and the settings object lookup before
them) are not unit tested either; they need a system whose producers publish the
device objects.

### How to run the tests

```text
meson setup build -Dtests=enabled
meson test -C build nvidia_nst_test
meson test -C build nvidia_nst_manifest_test
```

The test binary is built from `test/meson.build` (`srcfiles_unittest`); it needs
no D-Bus connection and no settings object. The ninja target is
`test/nvidia_nst_test`. Native run on a development host: the host compiler is
newer than the CI image's, so configure with `-Dwerror=false` (the CI build
keeps `-Dwerror=true`); without an installed phosphor-dbus-interfaces the two
library objects that include its generated headers (`redfish.cpp`,
`redfish_nvidia.cpp`) do not compile, and the NST test does not need them, so
`ninja -C build -k 0 test/nvidia_nst_test`, an archive of the compiled
`libbmcweblib.a.p` objects and the link command from
`ninja -C build -t commands test/nvidia_nst_test` give the binary; run it
directly (`build/test/nvidia_nst_test`) and read the case count from its summary
line.

### Where to look

- `parseEndpoint` and `validHostName`: the only input validation of operator
  data; `boost::urls` parses, the allow-lists are ours.
- `planWrites`: the switch-off rule, the endpoint lock, the equal-only and
  actuation rules, the producer's actuation object following the telemetry
  destination and the fixed write order above; every branch has a test.
- `readSettings`: three chained `GetAll`, one per object; the telemetry object
  decides 404, the actuation object is required, the ingress object decides the
  shape.
- `Collect` (`nvidia_nst_manifest.hpp`): one per manifest GET; `pending` counts
  the outstanding `GetAll`s and `failed` makes the first error the only reply.
- `deviceObjectsOf`, `unpackDevice` and `sortDevices`: the only place the mapper
  answer and the device properties are interpreted; no service name, no path
  prefix, no count is assumed.
- `composeSensorManifest` and `composeKnobManifest`: the only place the response
  layout is built.
- `loadStaticManifest`: the file is read on the bmcweb loop on every sensor
  manifest GET.
- `writeSettings`: the recursion holds `asyncResp` and the write list by
  `shared_ptr`; `afterSetProperty` writes the error reply and the chain stops on
  the first `ec`.
