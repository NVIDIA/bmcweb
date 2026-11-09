// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright OpenBMC Authors
#include "http/http_body.hpp"
#include "http/http_client.hpp"
#include "http_response.hpp"
#include "ssl_key_handler.hpp"

#include <unistd.h>

#include <boost/asio/buffer.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address_v4.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/readable_pipe.hpp>
#include <boost/asio/ssl/context.hpp>
#include <boost/asio/ssl/stream.hpp>
#include <boost/asio/ssl/stream_base.hpp>
#include <boost/asio/write.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/http/fields_fwd.hpp>
#include <boost/beast/http/message_fwd.hpp>
#include <boost/beast/http/read.hpp>
#include <boost/beast/http/status.hpp>
#include <boost/beast/http/string_body_fwd.hpp>
#include <boost/beast/http/verb.hpp>
#include <boost/system/error_code.hpp>
#include <boost/url/url.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>

#include "gtest/gtest.h"

namespace crow
{
namespace
{
using Tcp = boost::asio::ip::tcp;
using TlsStream = boost::asio::ssl::stream<Tcp::socket>;

// Consume the request before closing: unread request bytes can turn a normal
// TCP close into a reset and obscure the TLS/relay lifecycle being tested.
template <typename Stream>
void readRequestAndReply(const std::shared_ptr<Stream>& stream,
                         std::string wire, std::function<void()> finish)
{
    auto buffer = std::make_shared<boost::beast::flat_buffer>();
    auto request = std::make_shared<
        boost::beast::http::request<boost::beast::http::string_body>>();
    auto response = std::make_shared<std::string>(std::move(wire));
    boost::beast::http::async_read(
        *stream, *buffer, *request,
        [stream, buffer, request, response, finish = std::move(finish)](
            boost::system::error_code ec, std::size_t) {
            EXPECT_FALSE(ec) << ec.message();
            if (ec)
            {
                return;
            }
            EXPECT_EQ(request->method(), boost::beast::http::verb::get);
            boost::asio::async_write(
                *stream, boost::asio::buffer(*response),
                [stream, response,
                 finish](boost::system::error_code writeEc, std::size_t) {
                    EXPECT_FALSE(writeEc) << writeEc.message();
                    if (!writeEc)
                    {
                        finish();
                    }
                });
        });
}

std::string bufferedReply()
{
    return "HTTP/1.1 200 OK\r\n"
           "Content-Type: application/json\r\n"
           "Content-Length: 2\r\n"
           "Connection: close\r\n\r\n{}";
}

std::shared_ptr<ConnectionPolicy> singleConnectionPolicy()
{
    auto policy = std::make_shared<ConnectionPolicy>();
    policy->maxConnections = 1;
    policy->maxRetryAttempts = 0;
    return policy;
}

TEST(HttpClientLifecycle, LateTimerCallbacksDoNotRetainCompletedConnection)
{
    boost::asio::io_context ioc;
    Tcp::acceptor acceptor(
        ioc, Tcp::endpoint(boost::asio::ip::address_v4::loopback(), 0));
    auto peer = std::make_shared<Tcp::socket>(ioc);
    acceptor.async_accept(*peer, [&acceptor,
                                  peer](boost::system::error_code ec) {
        ASSERT_FALSE(ec) << ec.message();
        acceptor.close();
        readRequestAndReply(peer,
                            "HTTP/1.1 200 OK\r\n"
                            "Content-Type: application/json\r\n"
                            "Content-Length: 2\r\n"
                            "Connection: keep-alive\r\n\r\n{}",
                            [] {});
    });
    const boost::urls::url url(
        "http://127.0.0.1:" + std::to_string(acceptor.local_endpoint().port()) +
        "/lifecycle");
    auto policy = singleConnectionPolicy();
    int responseChecks = 0;
    policy->invalidResp = [&responseChecks](unsigned int) {
        ++responseChecks;
        return boost::system::error_code{};
    };
    auto conn = std::make_shared<ConnectionInfo>(
        ioc, "HttpClientTest", policy, url,
        ensuressl::VerifyCertificate::NoVerify, 0);
    std::weak_ptr<ConnectionInfo> weakConn = conn;
    int responses = 0;
    conn->req.method(boost::beast::http::verb::get);
    conn->req.target("/lifecycle");
    conn->callback =
        [&conn, &responses](bool keepAlive, uint32_t, Response& response) {
            EXPECT_TRUE(keepAlive);
            EXPECT_TRUE(conn->available());
            EXPECT_EQ(response.result(), boost::beast::http::status::ok);
            ++responses;
            conn.reset();
        };
    conn->startRequest();
    for (int step = 0; responseChecks < 2 && step < 64; ++step)
    {
        ASSERT_EQ(ioc.run_one_for(std::chrono::seconds(1)), 1U);
    }
    ASSERT_EQ(responseChecks, 2);
    // The I/O retired; queued timer callbacks must not retain the connection.
    EXPECT_FALSE(conn);
    EXPECT_TRUE(weakConn.expired());
    EXPECT_EQ(responses, 1);
    EXPECT_GT(ioc.poll(), 0U);
    EXPECT_TRUE(ioc.stopped());
}

TEST(HttpClientLifecycle, QueuedHttpsRequestsDrainOrderlyShutdownBeforeReuse)
{
    boost::asio::io_context ioc;
    boost::asio::ssl::context context(boost::asio::ssl::context::tls_server);
    const std::string pem = ensuressl::generateSslCertificate("localhost");
    ASSERT_FALSE(pem.empty());
    boost::system::error_code ec;
    context.use_certificate_chain(boost::asio::buffer(pem), ec);
    ASSERT_FALSE(ec) << ec.message();
    context.use_private_key(boost::asio::buffer(pem),
                            boost::asio::ssl::context::pem, ec);
    ASSERT_FALSE(ec) << ec.message();

    Tcp::acceptor acceptor(
        ioc, Tcp::endpoint(boost::asio::ip::address_v4::loopback(), 0));
    const boost::urls::url url(
        "https://127.0.0.1:" +
        std::to_string(acceptor.local_endpoint().port()) + "/lifecycle");
    int accepts = 0;
    int handshakes = 0;
    int shutdowns = 0;
    std::function<void()> acceptNext;
    acceptNext = [&ioc, &context, &acceptor, &accepts, &handshakes, &shutdowns,
                  &acceptNext] {
        auto stream = std::make_shared<TlsStream>(ioc, context);
        acceptor.async_accept(
            stream->next_layer(),
            [&acceptor, &accepts, &handshakes, &shutdowns, &acceptNext,
             stream](boost::system::error_code acceptEc) {
                EXPECT_FALSE(acceptEc) << acceptEc.message();
                if (acceptEc)
                {
                    return;
                }
                ++accepts;
                if (accepts == 2)
                {
                    acceptor.close();
                }
                stream->async_handshake(
                    boost::asio::ssl::stream_base::server,
                    [&handshakes, &shutdowns, &acceptNext,
                     stream](boost::system::error_code handshakeEc) {
                        EXPECT_FALSE(handshakeEc) << handshakeEc.message();
                        if (handshakeEc)
                        {
                            return;
                        }
                        ++handshakes;
                        readRequestAndReply(
                            stream, bufferedReply(),
                            [&shutdowns, &acceptNext, stream] {
                                // Success (not EOF/stream_truncated) proves the
                                // client also sent close_notify before
                                // reconnecting.
                                stream->async_shutdown(
                                    [&shutdowns, &acceptNext, stream](
                                        boost::system::error_code shutdownEc) {
                                        EXPECT_FALSE(shutdownEc)
                                            << shutdownEc.message();
                                        ++shutdowns;
                                        boost::system::error_code closeEc;
                                        stream->next_layer().close(closeEc);
                                        if (shutdowns == 1)
                                        {
                                            acceptNext();
                                        }
                                    });
                            });
                    });
            });
    };
    acceptNext();

    auto policy = singleConnectionPolicy();
    std::weak_ptr<ConnectionPolicy> weakPolicy = policy;
    auto client = std::make_unique<HttpClient>(ioc, policy);
    std::array<int, 2> callbacks{};
    boost::beast::http::fields headers;
    // Both are submitted before running Asio, so the second must queue behind
    // the first in the single-slot pool, rather than use an idle connection.
    for (std::size_t index = 0; index < callbacks.size(); ++index)
    {
        client->sendDataWithCallback(
            "", url, ensuressl::VerifyCertificate::NoVerify, headers,
            boost::beast::http::verb::get,
            [&callbacks, &shutdowns, index](Response& response) {
                ++callbacks[index];
                EXPECT_EQ(response.result(), boost::beast::http::status::ok);
                EXPECT_EQ(response.response.body().str(), "{}");
                if (index == 1)
                {
                    EXPECT_EQ(callbacks[0], 1);
                    EXPECT_GE(shutdowns, 1);
                }
            });
    }

    ioc.run_for(std::chrono::seconds(5));
    // Do not stop the context in callbacks: canceled deadlines and shutdown
    // handlers must actually drain, including after the final callback.
    EXPECT_TRUE(ioc.stopped());
    EXPECT_EQ(callbacks, (std::array<int, 2>{1, 1}));
    EXPECT_EQ(accepts, 2);
    EXPECT_EQ(handshakes, 2);
    EXPECT_EQ(shutdowns, 2);
    EXPECT_FALSE(acceptor.is_open());
    client.reset();
    policy.reset();
    // Every ConnectionInfo owns its policy. A self-owning asynchronous handler
    // left behind after client destruction would keep this weak pointer alive.
    EXPECT_TRUE(weakPolicy.expired());
}

TEST(HttpClientLifecycle, FailedHttpsRequestIsRetriedOnNewConnection)
{
    boost::asio::io_context ioc;
    boost::asio::ssl::context context(boost::asio::ssl::context::tls_server);
    const std::string pem = ensuressl::generateSslCertificate("localhost");
    ASSERT_FALSE(pem.empty());
    boost::system::error_code ec;
    context.use_certificate_chain(boost::asio::buffer(pem), ec);
    ASSERT_FALSE(ec) << ec.message();
    context.use_private_key(boost::asio::buffer(pem),
                            boost::asio::ssl::context::pem, ec);
    ASSERT_FALSE(ec) << ec.message();

    Tcp::acceptor acceptor(
        ioc, Tcp::endpoint(boost::asio::ip::address_v4::loopback(), 0));
    const boost::urls::url url(
        "https://127.0.0.1:" +
        std::to_string(acceptor.local_endpoint().port()) + "/lifecycle");
    int accepts = 0;
    int handshakes = 0;
    std::function<void()> acceptNext;
    acceptNext = [&ioc, &context, &acceptor, &accepts, &handshakes,
                  &acceptNext] {
        auto stream = std::make_shared<TlsStream>(ioc, context);
        acceptor.async_accept(
            stream->next_layer(),
            [&acceptor, &accepts, &handshakes, &acceptNext,
             stream](boost::system::error_code acceptEc) {
                EXPECT_FALSE(acceptEc) << acceptEc.message();
                if (acceptEc)
                {
                    return;
                }
                ++accepts;
                if (accepts == 1)
                {
                    // Fail the first attempt's TLS handshake, so the request
                    // must go through the retry policy.
                    boost::system::error_code closeEc;
                    stream->next_layer().close(closeEc);
                    acceptNext();
                    return;
                }
                acceptor.close();
                stream->async_handshake(
                    boost::asio::ssl::stream_base::server,
                    [&handshakes, stream](boost::system::error_code hsEc) {
                        EXPECT_FALSE(hsEc) << hsEc.message();
                        if (hsEc)
                        {
                            return;
                        }
                        ++handshakes;
                        readRequestAndReply(stream, bufferedReply(), [stream] {
                            stream->async_shutdown(
                                [stream](boost::system::error_code) {
                                    boost::system::error_code closeEc;
                                    stream->next_layer().close(closeEc);
                                });
                        });
                    });
            });
    };
    acceptNext();

    auto policy = singleConnectionPolicy();
    policy->maxRetryAttempts = 1;
    std::weak_ptr<ConnectionPolicy> weakPolicy = policy;
    auto client = std::make_unique<HttpClient>(ioc, policy);
    int callbacks = 0;
    boost::beast::http::fields headers;
    client->sendDataWithCallback(
        "", url, ensuressl::VerifyCertificate::NoVerify, headers,
        boost::beast::http::verb::get, [&callbacks](Response& response) {
            ++callbacks;
            EXPECT_EQ(response.result(), boost::beast::http::status::ok);
            EXPECT_EQ(response.response.body().str(), "{}");
        });

    ioc.run_for(std::chrono::seconds(5));
    // A stranded retry leaves the context waiting on the second accept.
    EXPECT_TRUE(ioc.stopped());
    EXPECT_EQ(callbacks, 1);
    EXPECT_EQ(accepts, 2);
    EXPECT_EQ(handshakes, 1);
    EXPECT_FALSE(acceptor.is_open());
    client.reset();
    policy.reset();
    EXPECT_TRUE(weakPolicy.expired());
}

TEST(HttpClientLifecycle, TruncatedBinaryRelayDrainsBeforeImmediateReuse)
{
    boost::asio::io_context ioc;
    Tcp::acceptor acceptor(
        ioc, Tcp::endpoint(boost::asio::ip::address_v4::loopback(), 0));
    const boost::urls::url url(
        "http://127.0.0.1:" + std::to_string(acceptor.local_endpoint().port()) +
        "/lifecycle");
    // Small enough not to require pipe capacity assumptions, with binary NULs
    // to verify that the relay is not accidentally taking a text-only path.
    const std::string partialBody(1024, '\0');
    const std::size_t claimedSize = partialBody.size() * 2;
    const std::string truncatedReply =
        "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\n"
        "Content-Length: " +
        std::to_string(claimedSize) + "\r\n\r\n" + partialBody;
    int accepts = 0;
    std::function<void()> acceptNext;
    acceptNext = [&ioc, &acceptor, &accepts, &acceptNext, &truncatedReply] {
        auto socket = std::make_shared<Tcp::socket>(ioc);
        acceptor.async_accept(*socket, [&acceptor, &accepts, &acceptNext,
                                        &truncatedReply,
                                        socket](boost::system::error_code ec) {
            EXPECT_FALSE(ec) << ec.message();
            if (ec)
            {
                return;
            }
            ++accepts;
            const bool first = accepts == 1;
            if (!first)
            {
                acceptor.close();
            }
            readRequestAndReply(socket,
                                first ? truncatedReply : bufferedReply(),
                                [&acceptNext, socket, first] {
                                    // Deliberately omit half the declared body
                                    // and close TCP. There is no valid HTTP
                                    // message completion on this socket.
                                    boost::system::error_code closeEc;
                                    socket->close(closeEc);
                                    if (first)
                                    {
                                        acceptNext();
                                    }
                                });
        });
    };
    acceptNext();

    boost::asio::readable_pipe reader(ioc);
    std::array<char, 4096> buffer{};
    std::string received;
    bool pipeEof = false;
    std::function<void()> onPipeEof;
    std::function<void()> readNext;
    readNext = [&reader, &buffer, &received, &pipeEof, &onPipeEof, &readNext] {
        reader.async_read_some(
            boost::asio::buffer(buffer),
            [&buffer, &received, &pipeEof, &onPipeEof,
             &readNext](boost::system::error_code ec, std::size_t size) {
                received.append(buffer.data(), size);
                if (ec)
                {
                    EXPECT_EQ(ec, boost::asio::error::eof);
                    pipeEof = ec == boost::asio::error::eof;
                    if (pipeEof)
                    {
                        onPipeEof();
                    }
                    return;
                }
                readNext();
            });
    };

    auto policy = singleConnectionPolicy();
    std::weak_ptr<ConnectionPolicy> weakPolicy = policy;
    auto client = std::make_shared<ConnectionInfo>(
        ioc, "HttpClientLifecycleTest", policy, url,
        ensuressl::VerifyCertificate::NoVerify, 0);
    std::array<int, 2> callbacks{};
    int relayCompletions = 0;
    client->req.method(boost::beast::http::verb::get);
    client->req.target("/lifecycle");
    client->callback = [&callbacks, &reader,
                        &readNext](bool, uint32_t, Response& response) {
        ++callbacks[0];
        EXPECT_EQ(response.result(), boost::beast::http::status::ok);
        ASSERT_TRUE(response.response.body().file().is_open());
        int fd = ::dup(response.response.body().file().native_handle());
        ASSERT_GE(fd, 0);
        boost::system::error_code ec;
        reader.assign(fd, ec);
        if (ec)
        {
            ::close(fd);
        }
        ASSERT_FALSE(ec) << ec.message();
        readNext();
    };
    onPipeEof = [&client, &relayCompletions, &callbacks] {
        EXPECT_TRUE(client->available());
        ++relayCompletions;
        client->req.method(boost::beast::http::verb::get);
        client->req.target("/lifecycle");
        client->callback = [&callbacks, &client](bool keepAlive, uint32_t,
                                                 Response& response) {
            ++callbacks[1];
            EXPECT_FALSE(keepAlive);
            EXPECT_TRUE(client->available());
            EXPECT_EQ(callbacks[0], 1);
            EXPECT_EQ(response.result(), boost::beast::http::status::ok);
            EXPECT_EQ(response.response.body().str(), "{}");
            EXPECT_FALSE(response.response.body().file().is_open());
        };
        client->startRequest();
    };
    client->startRequest();

    ioc.run_for(std::chrono::seconds(5));
    EXPECT_TRUE(ioc.stopped());
    EXPECT_EQ(callbacks, (std::array<int, 2>{1, 1}));
    EXPECT_EQ(relayCompletions, 1);
    EXPECT_EQ(accepts, 2);
    EXPECT_FALSE(acceptor.is_open());
    EXPECT_TRUE(pipeEof);
    EXPECT_EQ(received, partialBody);
    EXPECT_LT(received.size(), claimedSize);
    client.reset();
    policy.reset();
    EXPECT_TRUE(weakPolicy.expired());
}
} // namespace
} // namespace crow
