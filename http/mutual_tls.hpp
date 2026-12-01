// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright OpenBMC Authors
#pragma once

#include "ossl_wrappers.hpp"
#include "sessions.hpp"

#include <boost/asio/ip/address.hpp>

#include <memory>

// Returns a guard owning the mTLS session, or nullptr if the peer is refused.
std::shared_ptr<persistent_data::MtlsSessionGuard> verifyMtlsUser(
    const boost::asio::ip::address& clientIp, OpenSSLSSL& ssl);
