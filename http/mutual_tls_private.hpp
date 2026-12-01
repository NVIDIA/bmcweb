// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright OpenBMC Authors
#pragma once

#include "ossl_wrappers.hpp"

#include <functional>
#include <string>
#include <string_view>

// Returns true if the certificate user maps to an existing local account.
// Defaults to a passwd lookup; tests may replace it.
std::function<bool(std::string_view)>& mtlsUserExistsHook();

std::string getUPNFromCert(OpenSSLX509& peerCert, std::string_view hostname);

bool isUPNMatch(std::string_view upn, std::string_view hostname);
