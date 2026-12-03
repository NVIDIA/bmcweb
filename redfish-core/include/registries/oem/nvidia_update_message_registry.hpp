// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright OpenBMC Authors
#pragma once
/****************************************************************
 *                 READ THIS WARNING FIRST
 * This is an auto-generated header which contains definitions
 * for Redfish DMTF defined messages.
 * DO NOT modify this registry outside of running the
 * parse_registries.py script.  The definitions contained within
 * this file are owned by DMTF.  Any modifications to these files
 * should be first pushed to the relevant registry in the DMTF
 * github organization.
 ***************************************************************/
#include "registries.hpp"

#include <array>

// clang-format off

namespace redfish::registries
{
struct NvidiaUpdate
{
static constexpr Header header = {
    "Copyright 2024 Nvidia. All rights reserved.",
    "#MessageRegistry.v1_4_0.MessageRegistry",
    1,
    4,
    0,
    "Nvidia Message Registry",
    "en",
    "This registry defines the update messages for Nvidia.",
    "NvidiaUpdate",
    "Nvidia",
};

static constexpr const char* url =
    "";

static constexpr std::array registry =
{
    MessageEntry{
        "ActivateSuccessful",
        {
            "Indicates that image is successfully activated on the device",
            "Device %1 is successfully activated with image %2.",
            "OK",
            2,
            {
                "string",
                "string",
            },
            "None.",
        }},
    MessageEntry{
        "ApplyCompleteTimedOut",
        {
            "Reports a firmware update status or failure.",
            "Firmware update timed out waiting for ApplyComplete for component '%1'.",
            "Critical",
            1,
            {
                "string",
            },
            "Retry the firmware update. If the failure persists, collect the BMC and target-device logs and contact support.",
        }},
    MessageEntry{
        "ComponentDowngradeRejected",
        {
            "Reports a firmware update status or failure.",
            "Component '%1' in the package with version '%2' has comparison stamp '%3', lower than the comparison stamp of the installed version, so the update was rejected.",
            "Critical",
            3,
            {
                "string",
                "string",
                "string",
            },
            "Use a firmware package containing an upgrade for the installed component. To intentionally downgrade firmware, set the Redfish ForceUpdate parameter to true, then retry the firmware update.",
        }},
    MessageEntry{
        "ComponentImageAuthenticationFailed",
        {
            "Reports a firmware update status or failure.",
            "Component '%1' version '%2' in package '%3' was rejected because image authentication failed (VerifyComplete: IMAGE_AUTH_FAIL (0x95)).",
            "Critical",
            3,
            {
                "string",
                "string",
                "string",
            },
            "Use a firmware package containing a correctly signed image for the target device, then retry the firmware update. If the failure persists, collect the BMC and target-device logs and contact support.",
        }},
    MessageEntry{
        "ComponentImageIdentical",
        {
            "Indicates that a package component matches the installed component.",
            "Component '%1' in the package with version '%2' has comparison stamp '%3', matching the comparison stamp of the installed version, so the update was skipped.",
            "OK",
            3,
            {
                "string",
                "string",
                "string",
            },
            "No action is required. To reinstall the same firmware, set the Redfish ForceUpdate parameter to true.",
        }},
    MessageEntry{
        "ComponentImageNotSupported",
        {
            "PassComponentTable Component Image Not Supported.",
            "Device '%1' reported that component '%2' in firmware package '%3' is unsupported (PLDM PassComponentTable: COMPONENT_NOT_SUPPORTED (0x06)). The update continues using the existing component-update policy.",
            "OK",
            3,
            {
                "string",
                "string",
                "string",
            },
            "No action is required for this message alone. The update continues using the existing component-update policy. If the update fails, use a compatible and complete firmware package and retry.",
        }},
    MessageEntry{
        "ComponentImageSecurityVersionRejected",
        {
            "Reports a firmware update status or failure.",
            "Component '%1' version '%2' in package '%3' was rejected because its security version does not meet the device's requirement (VerifyComplete: SECURITY_VERSION_REJECTED (0x93)).",
            "Critical",
            3,
            {
                "string",
                "string",
                "string",
            },
            "Use a firmware package containing an image whose security version meets or exceeds the device's current security version, then retry the firmware update. If the failure persists, collect the BMC and target-device logs and contact support.",
        }},
    MessageEntry{
        "ComponentImageSetIncomplete",
        {
            "PassComponentTable Component Image Set Incomplete.",
            "Device '%1' reported an incomplete component image set for component '%2' (PLDM PassComponentTable: INCOMPLETE_COMPONENT_IMAGE_SET (0x08)). The update continues using the existing component-update policy.",
            "OK",
            2,
            {
                "string",
                "string",
            },
            "No action is required for this message alone. The update continues using the existing component-update policy. If the update fails, use a compatible and complete firmware package and retry.",
        }},
    MessageEntry{
        "ComponentImageSigningKeyRevoked",
        {
            "Reports a firmware update status or failure.",
            "Component '%1' version '%2' in package '%3' was rejected because its signing key is revoked (VerifyComplete: SIGNING_KEY_REVOKED (0x94)).",
            "Critical",
            3,
            {
                "string",
                "string",
                "string",
            },
            "Use a firmware package signed with a key that the target device trusts. In production systems, this error indicates that a debug-signed image update was attempted without the debug token installed. Verify the debug token installation status using the LogService.CollectDiagnosticData API with the DebugTokenStatus parameter. If the tokens are not installed, follow the debug token installation steps, then retry the firmware update.",
        }},
    MessageEntry{
        "ComponentImageSkuMismatch",
        {
            "Reports a firmware update status or failure.",
            "Component '%1' version '%2' in package '%3' was rejected because its SKU is incompatible with the target (VerifyComplete: AP_SKU_MISMATCH (0x97)).",
            "Critical",
            3,
            {
                "string",
                "string",
                "string",
            },
            "Use a firmware package containing an image for the target SKU, then retry the firmware update. If the failure persists, collect the BMC and target-device logs and contact support.",
        }},
    MessageEntry{
        "ComponentImageVerificationFailed",
        {
            "Reports a firmware update status or failure.",
            "Component '%1' version '%2' in package '%3' failed verification: %4.",
            "Critical",
            4,
            {
                "string",
                "string",
                "string",
                "string",
            },
            "Retry the firmware update with a known-good firmware package. If the failure persists, collect the BMC and target-device logs and contact support.",
        }},
    MessageEntry{
        "ComponentMetadataAuthenticationFailed",
        {
            "Reports a firmware update status or failure.",
            "Component '%1' version '%2' in package '%3' was rejected because its firmware metadata could not be authenticated (VerifyComplete: METADATA_AUTH_FAIL (0x91)).",
            "Critical",
            3,
            {
                "string",
                "string",
                "string",
            },
            "Use a firmware package containing a correctly signed image for the target device, then retry the firmware update. If the failure persists, verify the target device's trusted-key provisioning, then collect the BMC and target-device logs and contact support.",
        }},
    MessageEntry{
        "ComponentUpdateRejected",
        {
            "The device rejected the component in its PLDM UpdateComponent compatibility response.",
            "Device '%1' rejected component '%2' for PLDM command 'UpdateComponent' (component compatibility response code: %3).",
            "Critical",
            3,
            {
                "string",
                "string",
                "string",
            },
            "Verify that the firmware package contains a compatible and complete image set for the target, then retry the firmware update. If the failure recurs, collect the BMC and target-device logs and contact support.",
        }},
    MessageEntry{
        "ComponentUpdateSkipped",
        {
            "Indicates that update of component has been skipped",
            "The update operation for the component %1 is skipped because %2.",
            "OK",
            2,
            {
                "string",
                "string",
            },
            "None.",
        }},
    MessageEntry{
        "ComponentUpdateTime",
        {
            "Indicates the time taken to update a component",
            "The update operation for component '%1' completed in '%2'.",
            "OK",
            2,
            {
                "string",
                "string",
            },
            "None.",
        }},
    MessageEntry{
        "DOTActionResponseError",
        {
            "Indicates that an error occured for the requested DOT command.",
            "Requested DOT action has resulted in error of type '%1'.",
            "Warning",
            1,
            {
                "string",
            },
            "None.",
        }},
    MessageEntry{
        "DOTMCTPStatusError",
        {
            "Indicates that an MCTP error occured for the requested DOT command.",
            "Requested DOT action has resulted in MCTP error of type '%1'.",
            "Warning",
            1,
            {
                "string",
            },
            "None.",
        }},
    MessageEntry{
        "DebugTokenAlreadyInstalled",
        {
            "Indicates that the device has a token already installed and cannot finish current request.",
            "Debug token for device '%1' has already been installed.",
            "OK",
            1,
            {
                "string",
            },
            "None.",
        }},
    MessageEntry{
        "DebugTokenEraseFailed",
        {
            "Indicates that debug token erase operation has failed for the device.",
            "The operation to erase a debug token for device '%1' has failed with error '%2'",
            "Critical",
            2,
            {
                "string",
                "string",
            },
            "None.",
        }},
    MessageEntry{
        "DebugTokenEraseSkipped",
        {
            "Indicates that the debug token erase operation was skipped for the device.",
            "Debug token erase operation is skipped because %1.",
            "OK",
            1,
            {
                "string",
            },
            "None.",
        }},
    MessageEntry{
        "DebugTokenEraseSuccess",
        {
            "Signifies the successful completion of debug token erase.",
            "The operation to erase a debug token for device '%1' has been successfully completed.",
            "OK",
            1,
            {
                "string",
            },
            "None.",
        }},
    MessageEntry{
        "DebugTokenInstallationFailed",
        {
            "Indicates that debug token installation operation has failed for the device.",
            "The operation to install a debug token for device '%1' has failed with error '%2'",
            "Critical",
            2,
            {
                "string",
                "string",
            },
            "None.",
        }},
    MessageEntry{
        "DebugTokenInstallationSkipped",
        {
            "Indicates that debug token installation has been skipped.",
            "The debug token installation is skipped because %1.",
            "OK",
            1,
            {
                "string",
            },
            "None.",
        }},
    MessageEntry{
        "DebugTokenInstallationSuccess",
        {
            "Signifies the successful completion of debug token installation.",
            "The operation to install a debug token for device '%1' has been successfully completed.",
            "OK",
            1,
            {
                "string",
            },
            "None.",
        }},
    MessageEntry{
        "DebugTokenNotInstalled",
        {
            "Indicates that no debug token was installed on the device.",
            "Debug token is not installed on device '%1'.",
            "OK",
            1,
            {
                "string",
            },
            "None.",
        }},
    MessageEntry{
        "DebugTokenRequestSuccess",
        {
            "Signifies the successful completion of the debug token request.",
            "The operation to request a debug token for device '%1' has been successfully completed.",
            "OK",
            1,
            {
                "string",
            },
            "None.",
        }},
    MessageEntry{
        "DebugTokenStatusSuccess",
        {
            "Signifies the successful completion of the debug token status request.",
            "The operation to obtain a token status for device '%1' has been successfully completed.",
            "OK",
            1,
            {
                "string",
            },
            "None.",
        }},
    MessageEntry{
        "DebugTokenUnsupported",
        {
            "Indicates that the device does not support debug token functionality.",
            "Device '%1' does not support debug token functionality.",
            "OK",
            1,
            {
                "string",
            },
            "None.",
        }},
    MessageEntry{
        "EnterDOTRecovery",
        {
            "Indicates that the device has accepted an empty DOT blob and has successfully entered DOT recovery mode.",
            "The device %1 has accepted an empty DOT Blob and has successfully entered DOT recovery mode.",
            "OK",
            1,
            {
                "string",
            },
            "Perform an L1 reset, then proceed with a second firmware recovery update to initiate DOT recovery NSM commands, such as DOTOverride.",
        }},
    MessageEntry{
        "FirmwareDeviceAlreadyInUpdateMode",
        {
            "Device is already in update mode.",
            "Device '%1' is already in firmware update mode and cannot process PLDM command '%2' (PLDM_FWUP_ALREADY_IN_UPDATE_MODE (0x81)).",
            "Critical",
            2,
            {
                "string",
                "string",
            },
            "Wait for the existing firmware update to complete, then retry. If the device remains in update mode, collect the BMC and target-device logs and contact support.",
        }},
    MessageEntry{
        "FirmwareDeviceUnableToEnterUpdateMode",
        {
            "The device cannot enter firmware update mode, possibly because background copy is in progress or a firmware update rate limit has been reached.",
            "Device '%1' cannot enter firmware update mode (PLDM_FWUP_UNABLE_TO_INITIATE_UPDATE (0x8A)).",
            "Critical",
            1,
            {
                "string",
            },
            "Wait for background copy operation to complete and rate limit threshold to be cleared.",
        }},
    MessageEntry{
        "FirmwareDeviceUpdateIncomplete",
        {
            "Firmware activation failed because a dependent component image update was unsuccessful.",
            "Device '%1' cannot activate firmware because its update is incomplete (PLDM ActivateFirmware: PLDM_FWUP_INCOMPLETE_UPDATE (0x85)).",
            "Critical",
            1,
            {
                "string",
            },
            "Retry the complete firmware update so all required component images for the device are applied before activation. If the failure recurs, collect the BMC and target-device logs and contact support.",
        }},
    MessageEntry{
        "FirmwareDownloadTimedOut",
        {
            "Reports a firmware update status or failure.",
            "Firmware download for component '%1' timed out because the device stopped requesting data after the BMC sent %2 of %3 bytes.",
            "Critical",
            3,
            {
                "string",
                "string",
                "string",
            },
            "Retry the firmware update. If the failure persists, collect the BMC and target-device logs and contact support.",
        }},
    MessageEntry{
        "FirmwareInRecovery",
        {
            "Indicates that device had boot failure and currently entered firmware recovery mode which requires external fw recovery",
            "Firmware %1 is in Recovery.",
            "Critical",
            1,
            {
                "string",
            },
            "Perform device FW recovery",
        }},
    MessageEntry{
        "FirmwareNotInRecovery",
        {
            "Indicates that a firmware is not in Recovery Mode",
            "Firmware %1 is not in Recovery.",
            "OK",
            1,
            {
                "string",
            },
            "None.",
        }},
    MessageEntry{
        "FirmwarePackage",
        {
            "Indicates the firmware package that the update task is applying.",
            "The firmware package is '%1'.",
            "OK",
            1,
            {
                "string",
            },
            "None.",
        }},
    MessageEntry{
        "FirmwarePackageComponentImageMissing",
        {
            "Indicates that the firmware package does not contain a required update image for a target component.",
            "The firmware update for target '%1' cannot proceed because the firmware package does not contain a required update image.",
            "Critical",
            1,
            {
                "string",
            },
            "Provide a firmware package containing update images for all applicable platform components, and retry the firmware update.",
        }},
    MessageEntry{
        "FirmwarePackageDuplicateDeviceMatch",
        {
            "Multiple Firmware Device ID Records Match This Device.",
            "PLDM firmware package version '%1' has multiple Firmware Device ID Records matching device '%2'. The first matching record will be used.",
            "OK",
            2,
            {
                "string",
                "string",
            },
            "No action is required for the current update. For subsequent updates, use a firmware package in which only one Firmware Device ID Record matches each device.",
        }},
    MessageEntry{
        "FirmwarePackageEmpty",
        {
            "Indicates that the uploaded firmware package contains no data.",
            "The uploaded firmware package '%1' is empty.",
            "Warning",
            1,
            {
                "string",
            },
            "Use a firmware package intended for this platform that contains images for the target devices, then retry the update.",
        }},
    MessageEntry{
        "FirmwarePackageHeaderInvalid",
        {
            "Reports a firmware update status or failure.",
            "The PLDM firmware package header is invalid or unsupported.",
            "Critical",
            0,
            {},
            "Obtain a valid firmware package for this platform from a trusted source, verify that it was transferred without corruption, then retry the firmware update. If the failure persists, collect the logs and package details, then contact support.",
        }},
    MessageEntry{
        "FirmwarePackageHeaderUnavailable",
        {
            "Reports a firmware update status or failure.",
            "PLDM firmware package header is unavailable because the package could not be read or is too short.",
            "Critical",
            0,
            {},
            "Obtain a valid firmware package for this platform from a trusted source, verify that it was transferred without corruption, then retry the firmware update. If the failure persists, collect the logs and package details, then contact support.",
        }},
    MessageEntry{
        "FirmwarePackageMetadataInvalid",
        {
            "Reports a firmware update status or failure.",
            "The PLDM firmware package contains invalid or unsupported package metadata.",
            "Critical",
            0,
            {},
            "Obtain a valid firmware package for this platform from a trusted source, verify that it was transferred without corruption, then retry the firmware update. If the failure persists, collect the logs and package details, then contact support.",
        }},
    MessageEntry{
        "FirmwarePackageNoMatchingDevices",
        {
            "Reports a firmware update status or failure.",
            "No discovered firmware devices match the PLDM firmware package with version '%1'.",
            "Critical",
            1,
            {
                "string",
            },
            "Obtain a valid firmware package for this platform from a trusted source that contains images for the devices in this system, then retry the firmware update.",
        }},
    MessageEntry{
        "FirmwarePackageSizeExceeded",
        {
            "Indicates that the uploaded firmware package is larger than the maximum size the service supports.",
            "The firmware package '%1' of size %2 exceeds the maximum supported size of %3.",
            "Critical",
            3,
            {
                "string",
                "string",
                "string",
            },
            "Reduce the firmware package size below the maximum supported size and resubmit the update.",
        }},
    MessageEntry{
        "FirmwarePackageStagingError",
        {
            "Indicates that the service could not stage the uploaded firmware package.",
            "Staging of firmware package '%1' of size %2 failed: insufficient storage or memory to complete the request.",
            "Critical",
            2,
            {
                "string",
                "string",
            },
            "Retry firmware update operation; if it persists, reboot BMC.",
        }},
    MessageEntry{
        "FirmwareTransferCompletionTimedOut",
        {
            "Reports a firmware update status or failure.",
            "The device did not send TransferComplete for component '%1' before the firmware update operation timed out.",
            "Critical",
            1,
            {
                "string",
            },
            "Retry the firmware update. If the failure persists, collect the BMC and target-device logs and contact support.",
        }},
    MessageEntry{
        "FirmwareUpdateBlockedByWriteProtection",
        {
            "Reports a firmware update status or failure.",
            "Component '%1' could not be written to its storage because write protection is enabled.",
            "Critical",
            1,
            {
                "string",
            },
            "Disable write protection on the device, then retry the firmware update.",
        }},
    MessageEntry{
        "FirmwareUpdateInProgress",
        {
            "Indicates that a firmware update was refused because another firmware update is in progress.",
            "Firmware update task '%1' is already in progress.",
            "Warning",
            1,
            {
                "string",
            },
            "Monitor the active firmware update task and retry the update after it completes.",
        }},
    MessageEntry{
        "FirmwareUpdateInitiationError",
        {
            "Indicates that the PLDM Update Agent rejected the request to start the firmware update.",
            "The PLDM Update Agent could not access staged firmware package '%1' to start the update.",
            "Critical",
            1,
            {
                "string",
            },
            "Retry the firmware update. If the issue persists, reset the BMC and retry. If it still fails, collect the BMC logs and contact support.",
        }},
    MessageEntry{
        "FirmwareUpdateRetryRequested",
        {
            "Device needs more time to prepare for firmware update.",
            "Device '%1' requested a retry of PLDM command '%2' (PLDM_FWUP_RETRY_REQUEST_UPDATE (0x8E)). The BMC did not automatically retry this request.",
            "Critical",
            2,
            {
                "string",
                "string",
            },
            "Retry the firmware update. If the failure recurs, collect the BMC and target-device logs and contact support.",
        }},
    MessageEntry{
        "FirmwareUpdateTargetInvalid",
        {
            "Indicates that a requested firmware update target does not identify an updateable resource.",
            "The firmware update target '%1' does not identify an existing, updateable firmware inventory resource.",
            "Critical",
            1,
            {
                "string",
            },
            "Verify that every URI in the Targets property identifies an existing, updateable firmware inventory resource, then resubmit the update request.",
        }},
    MessageEntry{
        "FirmwareVerificationCompletionTimedOut",
        {
            "Reports a firmware update status or failure.",
            "The device did not send VerifyComplete for component '%1' before the firmware update operation timed out.",
            "Critical",
            1,
            {
                "string",
            },
            "Retry the firmware update. If the failure persists, collect the BMC and target-device logs and contact support.",
        }},
    MessageEntry{
        "ForceRecoveryPowerOffRequired",
        {
            "Indicates that force recovery could not put the component into recovery mode while the system is powered on.",
            "Force recovery of '%1' failed while the system is powered on.",
            "Warning",
            1,
            {
                "string",
            },
            "Power off the system with a DC power-off, preferably a graceful shutdown, keep AC power on, and request force recovery again.",
        }},
    MessageEntry{
        "ForceRecoveryPowerOnRequired",
        {
            "Indicates that the component is set to enter recovery mode the next time the system is powered on.",
            "Force recovery of '%1' is set.",
            "OK",
            1,
            {
                "string",
            },
            "Power on the system to continue the recovery.",
        }},
    MessageEntry{
        "HeaderValueInvalid",
        {
            "Indicates that a header value is invalid.",
            "Header value '%1' for header '%2' is invalid expected value is '%3'.",
            "Critical",
            3,
            {
                "string",
                "string",
                "string",
            },
            "Check the header value and expected value and resubmit the request again.",
        }},
    MessageEntry{
        "ImageCopyCompleted",
        {
            "Indicates that image copy had already been completed successfully.",
            "Image copy had already been completed successfully for '%1'.",
            "OK",
            1,
            {
                "string",
            },
            "None.",
        }},
    MessageEntry{
        "MalformedMultipartRequest",
        {
            "Indicates that the multipart request body could not be parsed.",
            "The multipart request could not be parsed: %1.",
            "Critical",
            1,
            {
                "string",
            },
            "Correct the multipart request formatting and resubmit the request.",
        }},
    MessageEntry{
        "PLDMCommandDecodingFailed",
        {
            "PLDM Command Response Decode Failure.",
            "PLDM command '%1' decoding failed for device '%2' with %3. Received bytes: %4.",
            "Critical",
            4,
            {
                "string",
                "string",
                "string",
                "string",
            },
            "Retry the firmware update. If the failure recurs, collect the BMC and target-device logs and contact support.",
        }},
    MessageEntry{
        "PLDMCommandEncodingFailed",
        {
            "PLDM Command Request Encode Failure.",
            "PLDM command '%1' encoding failed for device '%2' with %3.",
            "Critical",
            3,
            {
                "string",
                "string",
                "string",
            },
            "Retry the firmware update. If the failure recurs, collect the BMC logs and contact support.",
        }},
    MessageEntry{
        "PLDMCommandFailed",
        {
            "PLDM Command Invalid Response.",
            "PLDM command '%1' for device '%2' failed with completion code %3.",
            "Critical",
            3,
            {
                "string",
                "string",
                "string",
            },
            "Retry the firmware update. If the failure recurs, collect the BMC and target-device logs and contact support.",
        }},
    MessageEntry{
        "PLDMCommandInputInvalid",
        {
            "PLDM Command Request Length Rejected.",
            "PLDM command '%1' was rejected by device '%2' with %3. Request bytes: %4.",
            "Critical",
            4,
            {
                "string",
                "string",
                "string",
                "string",
            },
            "Retry the firmware update. If the failure recurs, collect the BMC and target-device logs, including the request bytes, and contact support.",
        }},
    MessageEntry{
        "PLDMCommandResponseTimedOut",
        {
            "PLDM Command Response Timeout.",
            "PLDM command '%1' timed out waiting for a response from device '%2'.",
            "Critical",
            2,
            {
                "string",
                "string",
            },
            "Retry the firmware update. If the failure recurs, collect the BMC and target-device logs and contact support.",
        }},
    MessageEntry{
        "PLDMCommandTimedOut",
        {
            "Reports a firmware update status or failure.",
            "PLDM command '%1' timed out for update target '%2'.",
            "Critical",
            2,
            {
                "string",
                "string",
            },
            "Retry the firmware update. If the failure persists, collect the BMC and target-device logs and contact support.",
        }},
    MessageEntry{
        "PLDMComponentResponseFailed",
        {
            "PassComponentTable Other Component Response.",
            "Device '%1' reported component response code '%3' for component '%2' in PassComponentTable. The update continues using the existing component-update policy.",
            "OK",
            3,
            {
                "string",
                "string",
                "string",
            },
            "No action is required for this message alone. The update continues using the existing component-update policy. If the update fails, use a compatible and complete firmware package and retry.",
        }},
    MessageEntry{
        "PLDMDeviceNotReady",
        {
            "Device Not Ready for a PLDM Command.",
            "Device '%1' is not ready to process PLDM command '%2' (PLDM_ERROR_NOT_READY (0x04)).",
            "Critical",
            2,
            {
                "string",
                "string",
            },
            "Wait for the device to become ready, then retry the firmware update. If the failure recurs, collect the BMC and target-device logs and contact support.",
        }},
    MessageEntry{
        "PackageHeaderChecksumMismatch",
        {
            "Reports a firmware update status or failure.",
            "PLDM firmware package failed header checksum validation. Expected checksum '%1'; calculated checksum '%2'.",
            "Critical",
            2,
            {
                "string",
                "string",
            },
            "Obtain a valid firmware package for this platform from a trusted source, verify that it was transferred without corruption, then retry the firmware update. If the failure persists, collect the logs and package details, then contact support.",
        }},
    MessageEntry{
        "PackagePayloadChecksumMismatch",
        {
            "Reports a firmware update status or failure.",
            "PLDM firmware package with version '%1' failed payload checksum validation. Expected checksum '%2'; calculated checksum '%3'.",
            "Critical",
            3,
            {
                "string",
                "string",
                "string",
            },
            "Obtain a valid firmware package for this platform from a trusted source, verify that it was transferred without corruption, then retry the firmware update. If the failure persists, collect the logs and package details, then contact support.",
        }},
    MessageEntry{
        "PackageSignatureIntegrityFailed",
        {
            "Reports a firmware update status or failure.",
            "The integrity check using the NVIDIA signature header failed for PLDM firmware package version '%1'.",
            "Critical",
            1,
            {
                "string",
            },
            "Obtain a valid firmware package for this platform from a trusted source, verify that it was transferred without corruption, then retry the firmware update. If the failure persists, collect the logs and package details, then contact support.",
        }},
    MessageEntry{
        "PackageSignatureRequired",
        {
            "Reports a firmware update status or failure.",
            "PLDM firmware package with version '%1' was rejected because the BMC requires an NVIDIA signature header to authenticate firmware packages.",
            "Critical",
            1,
            {
                "string",
            },
            "Obtain a valid firmware package for this platform from a trusted source that is signed by an authority trusted by this BMC and carries the NVIDIA signature header, then retry the firmware update.",
        }},
    MessageEntry{
        "PackageSignatureVerificationFailed",
        {
            "Reports a firmware update status or failure.",
            "Signature verification using the BMC-configured key failed for PLDM firmware package version '%1'.",
            "Critical",
            1,
            {
                "string",
            },
            "Obtain a valid firmware package for this platform from a trusted source that is signed by an authority trusted by this BMC, then retry the firmware update. If verification still fails with a known-good package, verify that the BMC is provisioned with the required verification key, then collect the logs and contact support.",
        }},
    MessageEntry{
        "PreUpdateValidationFailed",
        {
            "Indicates that a firmware update request was rejected because one or more target components failed pre-update validation.",
            "The firmware update request was rejected because one or more target components failed pre-update validation.",
            "Critical",
            0,
            {},
            "Review the accompanying messages that identify the affected components, resolve the reported conditions, and retry the firmware update request.",
        }},
    MessageEntry{
        "RecoveryStarted",
        {
            "Indicates that recovery has started on a component",
            "Firmware Recovery Started on %1.",
            "OK",
            1,
            {
                "string",
            },
            "None.",
        }},
    MessageEntry{
        "RecoverySuccessful",
        {
            "Indicates that recovery has successfully completed on a component",
            "Firmware %1 is successfully recovered.",
            "OK",
            1,
            {
                "string",
            },
            "None.",
        }},
    MessageEntry{
        "RequestedTargetNotSupportedByPackage",
        {
            "Reports a firmware update status or failure.",
            "Requested firmware update target '%1' is not supported by PLDM firmware package version '%2'.",
            "Critical",
            2,
            {
                "string",
                "string",
            },
            "Obtain a valid firmware package for this platform from a trusted source that contains an image for the requested target, then retry the firmware update.",
        }},
    MessageEntry{
        "RequestedTargetUnavailableForUpdate",
        {
            "Reports a firmware update status or failure.",
            "Requested firmware update target '%1' is unavailable because it was not discovered during PLDM firmware inventory refresh.",
            "Critical",
            1,
            {
                "string",
            },
            "Power on the target and verify its management connection, then retry the firmware update. If the target remains unavailable, follow the platform firmware recovery procedure.",
        }},
    MessageEntry{
        "SelfContainedActivationFailed",
        {
            "Live activation status poll returned an unexpected CurrentState/AuxState combination.",
            "Self-contained activation failed for device '%1': GetStatus returned unexpected states (%2).",
            "Critical",
            2,
            {
                "string",
                "string",
            },
            "Retry the firmware update. If the failure recurs, collect the BMC and target-device logs and contact support.",
        }},
    MessageEntry{
        "SelfContainedActivationNotPermitted",
        {
            "Live activation rejected because self-contained activation is not permitted.",
            "Device '%1' cannot perform the requested self-contained activation because its activation prerequisites are not met (PLDM ActivateFirmware: PLDM_FWUP_SELF_CONTAINED_ACTIVATION_NOT_PERMITTED (0x8C)).",
            "Critical",
            1,
            {
                "string",
            },
            "Use the device's supported firmware activation method. If live firmware activation is expected to be supported, collect the BMC and target-device logs and contact support.",
        }},
    MessageEntry{
        "SelfContainedActivationStatusCheckFailed",
        {
            "Live activation status poll returned a non-success completion code.",
            "Self-contained activation status check failed for device '%1': GetStatus returned %2.",
            "Critical",
            2,
            {
                "string",
                "string",
            },
            "Retry the firmware update. If the failure recurs, collect the BMC and target-device logs and contact support.",
        }},
    MessageEntry{
        "SelfContainedActivationTimedOut",
        {
            "Live activation exceeded the estimated completion window.",
            "Self-contained activation for device '%1' did not complete before the BMC polling window derived from the device-reported estimated activation time of %2 seconds expired.",
            "Critical",
            2,
            {
                "string",
                "string",
            },
            "Retry the firmware update. If the failure recurs, collect the BMC and target-device logs and contact support.",
        }},
    MessageEntry{
        "SignatureHeaderMalformed",
        {
            "Reports a firmware update status or failure.",
            "The NVIDIA signature header for PLDM firmware package version '%1' failed validation: %2.",
            "Critical",
            2,
            {
                "string",
                "string",
            },
            "Obtain a valid firmware package for this platform from a trusted source, verify that it was transferred without corruption, then retry the firmware update. If the failure persists, collect the logs and package details, then contact support.",
        }},
    MessageEntry{
        "SignatureHeaderVersionUnsupported",
        {
            "Reports a firmware update status or failure.",
            "PLDM firmware package version '%1' uses unsupported NVIDIA signature-header major version '%2'.",
            "Critical",
            2,
            {
                "string",
                "string",
            },
            "Obtain a valid firmware package for this platform from a trusted source that uses a supported NVIDIA signature-header version, then retry the firmware update.",
        }},

};

enum class Index
{
    activateSuccessful = 0,
    applyCompleteTimedOut = 1,
    componentDowngradeRejected = 2,
    componentImageAuthenticationFailed = 3,
    componentImageIdentical = 4,
    componentImageNotSupported = 5,
    componentImageSecurityVersionRejected = 6,
    componentImageSetIncomplete = 7,
    componentImageSigningKeyRevoked = 8,
    componentImageSkuMismatch = 9,
    componentImageVerificationFailed = 10,
    componentMetadataAuthenticationFailed = 11,
    componentUpdateRejected = 12,
    componentUpdateSkipped = 13,
    componentUpdateTime = 14,
    dOTActionResponseError = 15,
    dOTMCTPStatusError = 16,
    debugTokenAlreadyInstalled = 17,
    debugTokenEraseFailed = 18,
    debugTokenEraseSkipped = 19,
    debugTokenEraseSuccess = 20,
    debugTokenInstallationFailed = 21,
    debugTokenInstallationSkipped = 22,
    debugTokenInstallationSuccess = 23,
    debugTokenNotInstalled = 24,
    debugTokenRequestSuccess = 25,
    debugTokenStatusSuccess = 26,
    debugTokenUnsupported = 27,
    enterDOTRecovery = 28,
    firmwareDeviceAlreadyInUpdateMode = 29,
    firmwareDeviceUnableToEnterUpdateMode = 30,
    firmwareDeviceUpdateIncomplete = 31,
    firmwareDownloadTimedOut = 32,
    firmwareInRecovery = 33,
    firmwareNotInRecovery = 34,
    firmwarePackage = 35,
    firmwarePackageComponentImageMissing = 36,
    firmwarePackageDuplicateDeviceMatch = 37,
    firmwarePackageEmpty = 38,
    firmwarePackageHeaderInvalid = 39,
    firmwarePackageHeaderUnavailable = 40,
    firmwarePackageMetadataInvalid = 41,
    firmwarePackageNoMatchingDevices = 42,
    firmwarePackageSizeExceeded = 43,
    firmwarePackageStagingError = 44,
    firmwareTransferCompletionTimedOut = 45,
    firmwareUpdateBlockedByWriteProtection = 46,
    firmwareUpdateInProgress = 47,
    firmwareUpdateInitiationError = 48,
    firmwareUpdateRetryRequested = 49,
    firmwareUpdateTargetInvalid = 50,
    firmwareVerificationCompletionTimedOut = 51,
    forceRecoveryPowerOffRequired = 52,
    forceRecoveryPowerOnRequired = 53,
    headerValueInvalid = 54,
    imageCopyCompleted = 55,
    malformedMultipartRequest = 56,
    pLDMCommandDecodingFailed = 57,
    pLDMCommandEncodingFailed = 58,
    pLDMCommandFailed = 59,
    pLDMCommandInputInvalid = 60,
    pLDMCommandResponseTimedOut = 61,
    pLDMCommandTimedOut = 62,
    pLDMComponentResponseFailed = 63,
    pLDMDeviceNotReady = 64,
    packageHeaderChecksumMismatch = 65,
    packagePayloadChecksumMismatch = 66,
    packageSignatureIntegrityFailed = 67,
    packageSignatureRequired = 68,
    packageSignatureVerificationFailed = 69,
    preUpdateValidationFailed = 70,
    recoveryStarted = 71,
    recoverySuccessful = 72,
    requestedTargetNotSupportedByPackage = 73,
    requestedTargetUnavailableForUpdate = 74,
    selfContainedActivationFailed = 75,
    selfContainedActivationNotPermitted = 76,
    selfContainedActivationStatusCheckFailed = 77,
    selfContainedActivationTimedOut = 78,
    signatureHeaderMalformed = 79,
    signatureHeaderVersionUnsupported = 80,
};
}; // struct nvidia_update

[[gnu::constructor]] inline void registerNvidiaUpdate()
{ registerRegistry<NvidiaUpdate>(); }

} // namespace redfish::registries
