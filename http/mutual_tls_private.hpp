// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright OpenBMC Authors
#pragma once

#include <openssl/crypto.h>

#include <functional>
#include <string>
#include <string_view>

// Returns true if the certificate user maps to an existing local account.
// Defaults to a passwd lookup; tests may replace it.
std::function<bool(std::string_view)>& mtlsUserExistsHook();

std::string getCommonNameFromCert(X509* cert);

std::string getUPNFromCert(X509* peerCert, std::string_view hostname);

std::string getUsernameFromCert(X509* cert);

bool isUPNMatch(std::string_view upn, std::string_view hostname);
