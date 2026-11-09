// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright OpenBMC Authors
// SPDX-FileCopyrightText: Copyright 2020 Intel Corporation
#pragma once

#include "bmcweb_config.h"

#include "async_resolve.hpp"
#include "boost_formatters.hpp"
#include "http_body.hpp"
#include "http_response.hpp"
#include "logging.hpp"
#include "parsing.hpp"
#include "ssl_key_handler.hpp"

#include <fcntl.h>
#include <openssl/err.h>
#include <openssl/tls1.h>
#include <unistd.h>

#include <boost/asio.hpp>
#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/cancellation_signal.hpp>
#include <boost/asio/cancellation_state.hpp>
#include <boost/asio/connect.hpp>
#include <boost/asio/connect_pipe.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/readable_pipe.hpp>
#include <boost/asio/ssl/context.hpp>
#include <boost/asio/ssl/error.hpp>
#include <boost/asio/ssl/host_name_verification.hpp>
#include <boost/asio/ssl/stream.hpp>
#include <boost/asio/ssl/stream_base.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/writable_pipe.hpp>
#include <boost/asio/write.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/core/error.hpp>
#include <boost/beast/core/flat_static_buffer.hpp>
#include <boost/beast/http/field.hpp>
#include <boost/beast/http/fields.hpp>
#include <boost/beast/http/message.hpp>
#include <boost/beast/http/parser.hpp>
#include <boost/beast/http/read.hpp>
#include <boost/beast/http/status.hpp>
#include <boost/beast/http/verb.hpp>
#include <boost/beast/http/write.hpp>
#include <boost/container/devector.hpp>
#include <boost/optional/optional.hpp>
#include <boost/system/errc.hpp>
#include <boost/system/error_code.hpp>
#include <boost/url/host_type.hpp>
#include <boost/url/url.hpp>
#include <boost/url/url_view_base.hpp>

#include <algorithm>
#include <cassert>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace crow
{
// With Redfish Aggregation it is assumed we will connect to another
// instance of BMCWeb which can handle 100 simultaneous connections.
constexpr size_t maxPoolSize = 20;
constexpr size_t maxRequestQueueSize = 500;
constexpr unsigned int httpReadBodyLimit = 131072;
constexpr unsigned int httpReadBufferSize = 4096 * 8;

enum class ConnState
{
    initialized,
    resolveInProgress,
    resolveFailed,
    connectInProgress,
    connectFailed,
    connected,
    handshakeInProgress,
    handshakeFailed,
    sendInProgress,
    sendFailed,
    recvInProgress,
    recvFailed,
    idle,
    closed,
    suspended,
    terminated,
    abortConnection,
    sslInitFailed,
    retry
};

inline boost::system::error_code defaultRetryHandler(unsigned int respCode)
{
    // As a default, assume 200X is alright
    BMCWEB_LOG_DEBUG("Using default check for response code validity");
    if ((respCode < 200) || (respCode >= 300))
    {
        return boost::system::errc::make_error_code(
            boost::system::errc::result_out_of_range);
    }

    // Return 0 if the response code is valid
    return boost::system::errc::make_error_code(boost::system::errc::success);
};

// We need to allow retry information to be set before a message has been
// sent and a connection pool has been created
struct ConnectionPolicy
{
    uint32_t maxRetryAttempts = 5;

    // the max size of requests in bytes.  0 for unlimited
    boost::optional<uint64_t> requestByteLimit = httpReadBodyLimit;

    size_t maxConnections = 1;

    std::string retryPolicyAction = "TerminateAfterRetries";

    std::chrono::seconds retryIntervalSecs = std::chrono::seconds(0);
    std::function<boost::system::error_code(unsigned int respCode)>
        invalidResp = defaultRetryHandler;
};

struct PendingRequest
{
    boost::beast::http::request<bmcweb::HttpBody> req;
    std::function<void(bool, uint32_t, Response&)> callback;
    PendingRequest(
        boost::beast::http::request<bmcweb::HttpBody>&& reqIn,
        const std::function<void(bool, uint32_t, Response&)>& callbackIn) :
        req(std::move(reqIn)), callback(callbackIn)
    {}
};

namespace http = boost::beast::http;
// NVIDIA code start
struct StreamingState
{
    explicit StreamingState(boost::asio::io_context& ioc) :
        readPipe(ioc), writePipe(ioc), chunkStallTimer(ioc),
        streamingDeadline(ioc)
    {}
    boost::asio::readable_pipe readPipe;
    boost::asio::writable_pipe writePipe;
    boost::asio::steady_timer chunkStallTimer;
    boost::asio::steady_timer streamingDeadline;
    std::function<void()> onRelayDone;
    size_t contentLength = 0;
    size_t byteCount = 0;
};

// Returns 0 if Content-Length is absent or unparseable.
inline size_t parseStreamingContentLength(
    const http::response<bmcweb::HttpBody>& response)
{
    auto contentLengthIt =
        response.find(boost::beast::http::field::content_length);
    if (contentLengthIt == response.end())
    {
        BMCWEB_LOG_DEBUG(
            "afterReadHeader: HMC response has no Content-Length header; "
            "will not stream");
        return 0;
    }
    std::string_view val = contentLengthIt->value();
    size_t parsed = 0;
    auto [ptr, parseEc] = std::from_chars(val.begin(), val.end(), parsed);
    if (parseEc != std::errc{})
    {
        BMCWEB_LOG_WARNING(
            "afterReadHeader: failed to parse Content-Length '{}', "
            "will not stream",
            val);
        return 0;
    }
    return parsed;
}

inline bool isJsonResponse(const http::response<bmcweb::HttpBody>& response)
{
    auto contentTypeIt = response.find(boost::beast::http::field::content_type);
    if (contentTypeIt == response.end())
    {
        return false;
    }
    return isJsonContentType(contentTypeIt->value());
}

inline bool shouldStreamResponse(
    const http::response<bmcweb::HttpBody>& response, size_t contentLength,
    bool responseIsInvalid)
{
    if (isJsonResponse(response))
    {
        return false;
    }
    if (responseIsInvalid ||
        response.result() == boost::beast::http::status::no_content ||
        contentLength == 0)
    {
        return false;
    }
    return true;
}
// NVIDIA code end

// NOLINTNEXTLINE(cppcoreguidelines-special-member-functions)
class ConnectionInfo : public std::enable_shared_from_this<ConnectionInfo>
{
  private:
    ConnState state = ConnState::initialized;
    uint32_t retryCount = 0;
    // Set when a request is sent on a reused idle connection, to detect
    // stale connections that should be transparently reconnected.
    bool reusedIdleConn = false;
    std::string subId;
    std::shared_ptr<ConnectionPolicy> connPolicy;
    boost::urls::url host;
    ensuressl::VerifyCertificate verifyCert;
    uint32_t connId;
    // Data buffers
    // Nvidia code starts here
  public:
    http::request<bmcweb::HttpBody> req;

  private:
    std::optional<http::serializer<true, bmcweb::HttpBody>> serializer;

    // Nvidia code ends here
    using parser_type = http::response_parser<bmcweb::HttpBody>;
    std::optional<parser_type> parser;
    boost::beast::flat_static_buffer<httpReadBufferSize> buffer;
    Response res;

    // Async callables
    // Nvidia code starts here
  public:
    std::function<void(bool, uint32_t, Response&)> callback;
    std::function<void()> onComplete;

  private:
    std::move_only_function<void()> afterHeadersCallback;
    std::function<void()> onRelayDone;

    // Nvidia code ends here
    boost::asio::io_context& ioc;

    using Resolver = std::conditional_t<BMCWEB_DNS_RESOLVER == "systemd-dbus",
                                        async_resolve::Resolver,
                                        boost::asio::ip::tcp::resolver>;
    Resolver resolver;

    std::unique_ptr<boost::asio::ip::tcp::socket> conn;
    std::optional<boost::asio::ssl::stream<boost::asio::ip::tcp::socket&>>
        sslConn;

    boost::asio::steady_timer timer;

    // NVIDIA code start
    // Set only during active streaming.
    static constexpr std::chrono::minutes streamingDeadlineDuration{15};
    std::optional<StreamingState> streaming;
    // NVIDIA code end

    using Error = boost::system::error_code;
    struct Attempt
    {
        explicit Attempt(const boost::urls::url& hostIn) : host(hostIn) {}

        boost::asio::cancellation_signal cancellation;
        boost::asio::cancellation_state cancellationState{
            cancellation.slot(), boost::asio::enable_total_cancellation()};
        const boost::urls::url host;

        bool cancelled() const
        {
            return cancellationState.cancelled() !=
                   boost::asio::cancellation_type::none;
        }

        void cancel()
        {
            if (cancelled())
            {
                return;
            }
            cancellation.emit(boost::asio::cancellation_type::all);
        }
    };
    std::shared_ptr<Attempt> attempt;

    template <typename Handler>
    auto cancellable(Handler&& handler)
    {
        return boost::asio::bind_cancellation_slot(
            attempt->cancellationState.slot(),
            [self = shared_from_this(), current = attempt,
             handler = std::forward<Handler>(handler)](auto&&... args)
                requires std::is_invocable_v<const std::decay_t<Handler>&,
                                             decltype(args)...>
            {
                current->cancellationState.slot().clear();
                if (self->stopIfAborted())
                {
                    return;
                }
                if (current->cancelled())
                {
                    // The actual I/O (or post) has retired; transport storage
                    // can now be closed without racing its completion.
                    self->shutdownConn(false);
                }
                if constexpr (sizeof...(args) == 0)
                {
                    handler(std::forward<decltype(args)>(args)...);
                }
                else
                {
                    [&current, &handler](Error ec, auto&&... rest) {
                        if (current->cancelled())
                        {
                            ec = boost::asio::error::timed_out;
                        }
                        handler(ec, std::forward<decltype(rest)>(rest)...);
                    }(std::forward<decltype(args)>(args)...);
                }
            });
    }

    bool stopIfAborted()
    {
        if (state != ConnState::abortConnection)
        {
            return false;
        }
        // The actual I/O has retired; suppress its response, but acknowledge
        // request retirement independently through onComplete.
        callback = nullptr;
        shutdownConn(false);
        finishRequest(false);
        return true;
    }

    void resetAttempt(bool restart = true)
    {
        if (attempt)
        {
            attempt->cancellationState.slot().clear();
            attempt->cancel();
        }
        timer.cancel();
        if (streaming)
        {
            streaming->chunkStallTimer.cancel();
            streaming->streamingDeadline.cancel();
        }
        attempt = restart ? std::make_shared<Attempt>(host) : nullptr;
        serializer.reset();
        parser.reset();
        buffer.consume(buffer.size());
    }

    void finishRequest(bool keepAlive)
    {
        // The linear I/O chain has retired. Late deadline callbacks retain
        // only their detached attempt token.
        auto responseCallback = std::move(callback);
        auto completeCallback = std::move(onComplete);
        auto relayCallback = streaming ? std::move(streaming->onRelayDone)
                                       : std::function<void()>{};
        Response response = std::move(res);
        uint32_t completedConnId = connId;
        resetAttempt(false);
        streaming.reset();
        req.clear();
        req.body().clear();
        res.clear();
        callback = nullptr;
        onComplete = nullptr;
        retryCount = 0;
        reusedIdleConn = false;
        if (state != ConnState::terminated && state != ConnState::suspended)
        {
            state = keepAlive ? ConnState::idle : ConnState::closed;
        }
        // No old-request connection fields may be touched after callbacks:
        // either callback can synchronously submit another request.
        if (responseCallback)
        {
            responseCallback(keepAlive, completedConnId, response);
        }
        responseCallback = nullptr;
        if (relayCallback)
        {
            relayCallback();
        }
        if (completeCallback)
        {
            completeCallback();
        }
    }

    friend class ConnectionPool;

  public:
    bool available() const
    {
        return !attempt;
    }

    void abort()
    {
        if (!attempt)
        {
            return;
        }
        auto current = attempt;
        state = ConnState::abortConnection;
        current->cancel();
    }

    void startRequest(bool reuse = false)
    {
        assert(available());
        attempt = std::make_shared<Attempt>(host);
        reusedIdleConn = reuse;
        retryCount = 0;
        // Post the initial stage so setup failures also complete
        // asynchronously.
        boost::asio::post(ioc, cancellable([self = shared_from_this()] {
                              if (self->reusedIdleConn && self->conn->is_open())
                              {
                                  self->sendMessage();
                              }
                              else
                              {
                                  self->restartConnection();
                              }
                          }));
    }

    void doResolve()
    {
        state = ConnState::resolveInProgress;
        BMCWEB_LOG_DEBUG("Trying to resolve: {}, id: {}", host, connId);
        boost::urls::host_type hostType = host.host_type();
        if (hostType == boost::urls::host_type::name)
        {
            resolver.async_resolve(
                host.encoded_host_address(), host.port(),
                cancellable(std::bind_front(&ConnectionInfo::afterResolve, this,
                                            shared_from_this())));

            return;
        }
        // If we already have an ip address, no need to resolve
        boost::system::error_code ec;
        boost::asio::ip::address addr =
            boost::asio::ip::make_address(host.host_address(), ec);

        if (ec)
        {
            BMCWEB_LOG_ERROR(
                "Failed to parse already-parsed ip address.  This should not happen {}",
                host.host_address());
            state = ConnState::resolveFailed;
            waitAndRetry();
            return;
        }
        boost::asio::ip::tcp::endpoint end(addr, host.port_number());
        Resolver::results_type ip = Resolver::results_type::create(
            end, host.host_address(), host.port());
        afterResolve(shared_from_this(), boost::system::error_code(), ip);
    }

    void afterResolve(const std::shared_ptr<ConnectionInfo>& /*self*/,
                      const boost::system::error_code& ec,
                      const Resolver::results_type& endpointList)
    {
        if (ec || (endpointList.empty()))
        {
            BMCWEB_LOG_ERROR("Resolve failed: {} {}", ec.message(), host);
            state = ConnState::resolveFailed;
            waitAndRetry();
            return;
        }
        BMCWEB_LOG_DEBUG("Resolved {}, id: {}", host, connId);
        state = ConnState::connectInProgress;

        BMCWEB_LOG_DEBUG("Trying to connect to: {}, id: {}", host, connId);

        // avoid waiting long time for establishing the connection, especially
        // non-responsive devices.
        timer.expires_after(std::chrono::seconds(5));
        timer.async_wait(std::bind_front(onTimeout, attempt));

        boost::asio::async_connect(
            *conn, endpointList,
            cancellable(std::bind_front(&ConnectionInfo::afterConnect, this,
                                        shared_from_this())));
    }

    void afterConnect(const std::shared_ptr<ConnectionInfo>& /*self*/,
                      const boost::beast::error_code& ec,
                      const boost::asio::ip::tcp::endpoint& endpoint)
    {
        timer.cancel();
        if (ec)
        {
            BMCWEB_LOG_ERROR("Connect {}:{}, id: {} failed: {}",
                             host.encoded_host_address(), host.port(), connId,
                             ec.message());
            state = ConnState::connectFailed;
            waitAndRetry();
            return;
        }
        BMCWEB_LOG_DEBUG("Connected to: {}:{}, id: {}",
                         endpoint.address().to_string(), endpoint.port(),
                         connId);
        boost::system::error_code optionEc{};
        conn->set_option(boost::asio::ip::tcp::no_delay(true), optionEc);
        if (optionEc)
        {
            BMCWEB_LOG_WARNING(
                "Failed to set TCP_NODELAY for {}:{}, id: {}: {}",
                endpoint.address().to_string(), endpoint.port(), connId,
                optionEc.message());
        }
        if (sslConn)
        {
            doSslHandshake();
            return;
        }
        state = ConnState::connected;
        sendMessage();
    }

    void doSslHandshake()
    {
        if (!sslConn)
        {
            return;
        }
        auto& ssl = *sslConn;
        state = ConnState::handshakeInProgress;
        timer.expires_after(std::chrono::seconds(30));
        timer.async_wait(std::bind_front(onTimeout, attempt));
        ssl.async_handshake(
            boost::asio::ssl::stream_base::client,
            cancellable(std::bind_front(&ConnectionInfo::afterSslHandshake,
                                        this, shared_from_this())));
    }

    void afterSslHandshake(const std::shared_ptr<ConnectionInfo>& /*self*/,
                           const boost::beast::error_code& ec)
    {
        timer.cancel();
        if (ec)
        {
            BMCWEB_LOG_ERROR("SSL Handshake failed - id: {} error: {}", connId,
                             ec.message());
            state = ConnState::handshakeFailed;
            waitAndRetry();
            return;
        }
        BMCWEB_LOG_DEBUG("SSL Handshake successful - id: {}", connId);
        state = ConnState::connected;
        sendMessage();
    }

    void sendMessage(const std::shared_ptr<ConnectionInfo>& /*self*/ = nullptr)
    {
        // Drop any bytes left in the read buffer from a previous response
        buffer.consume(buffer.size());

        state = ConnState::sendInProgress;

        if (!serializer)
        {
            serializer.emplace(req);
        }

        armSendTimer();
        writeSome();
    }

  private:
    void armSendTimer()
    {
        // Nvidia code ends here
        timer.expires_after(std::chrono::seconds(60));
        timer.async_wait(std::bind_front(onTimeout, attempt));
        // Nvidia code starts here
    }

    void writeSome()
    {
        if (!serializer)
        {
            return;
        }
        auto& ser = *serializer;
        // Nvidia code ends here
        if (sslConn)
        {
            // Nvidia code starts here
            boost::beast::http::async_write_some(
                *sslConn, ser,
                // Nvidia code ends here
                cancellable(std::bind_front(&ConnectionInfo::afterWrite, this,
                                            shared_from_this())));
        }
        else
        {
            // Nvidia code starts here
            boost::beast::http::async_write_some(
                *conn, ser,
                cancellable(std::bind_front(&ConnectionInfo::afterWrite, this,
                                            shared_from_this())));
        }
    }

    // Nvidia code starts here
    void afterWriteHeaders(const std::shared_ptr<ConnectionInfo>& /*self*/,
                           const boost::beast::error_code& ec,
                           size_t /*bytesTransferred*/)
    {
        BMCWEB_LOG_DEBUG("afterWriteHeaders() called: {}", ec.message());
        if (ec && ec == boost::asio::error::operation_aborted)
        {
            BMCWEB_LOG_ERROR("sendHeaders() failed: {} {}", ec.message(), host);
        }
        afterHeadersCallback();
    }

    // Nvidia code ends here
    void afterWrite(const std::shared_ptr<ConnectionInfo>& /*self*/,
                    const boost::beast::error_code& ec, size_t bytesTransferred)
    {
        // Nvidia code starts here
        BMCWEB_LOG_DEBUG("afterWrite() called: {}", ec.message());
        // Nvidia code ends here
        // Nvidia code starts here
        // We would've blocked.  Requeue so that other handlers can run
        if (ec == boost::system::errc::operation_would_block ||
            ec == boost::system::errc::resource_unavailable_try_again)
        {
            boost::asio::post(
                ioc, cancellable(std::bind_front(&ConnectionInfo::sendMessage,
                                                 this, shared_from_this())));
            return;
        }
        // Nvidia code ends here
        if (ec)
        {
            // Nvidia code starts here
            serializer.reset();
            timer.cancel();
            // Nvidia code ends here
            BMCWEB_LOG_ERROR("sendMessage() failed: {} {}", ec.message(), host);
            state = ConnState::sendFailed;
            waitAndRetry();
            return;
        }
        BMCWEB_LOG_DEBUG("sendMessage() bytes transferred: {}",
                         bytesTransferred);

        // Nvidia code starts here
        // More body remains: re-arm the idle timeout and keep writing.
        if (serializer && !serializer->is_done())
        {
            armSendTimer();
            writeSome();
            return;
        }

        serializer.reset();
        timer.cancel();

        // Nvidia code ends here
        recvMessage();
    }

    void recvMessage()
    {
        state = ConnState::recvInProgress;

        parser_type& thisParser = parser.emplace();
        thisParser.body_limit(std::numeric_limits<std::uint64_t>::max());
        thisParser.get().body().setStreamingReceiver(true);

        timer.expires_after(std::chrono::seconds(60));
        timer.async_wait(std::bind_front(onTimeout, attempt));

        // Receive the HTTP response
        if (sslConn)
        {
            boost::beast::http::async_read_header(
                *sslConn, buffer, thisParser,
                cancellable(std::bind_front(&ConnectionInfo::afterReadHeader,
                                            this, shared_from_this())));
        }
        else
        {
            boost::beast::http::async_read_header(
                *conn, buffer, thisParser,
                cancellable(std::bind_front(&ConnectionInfo::afterReadHeader,
                                            this, shared_from_this())));
        }
    }

    // Header-first receive: routes to readJsonBody or startStreamingResponse.
    void handleReadHeaderError(const boost::beast::error_code& ec)
    {
        // Stale idle connection; reconnect without incrementing retry count.
        if (reusedIdleConn && (ec == boost::beast::http::error::end_of_stream ||
                               ec == boost::asio::error::eof))
        {
            BMCWEB_LOG_DEBUG(
                "Stale idle connection detected for {}, reconnecting", host);
            reusedIdleConn = false;
            shutdownConn(true);
            return;
        }
        BMCWEB_LOG_ERROR("afterReadHeader error: {} {}", ec, ec.message());
        timer.cancel();
        state = ConnState::recvFailed;
        waitAndRetry();
    }

    void readJsonBody()
    {
        if (!parser)
        {
            BMCWEB_LOG_ERROR("readJsonBody: parser not initialised");
            return;
        }
        // Tighten body limit now that we know it's JSON.
        parser->body_limit(connPolicy->requestByteLimit);
        if (sslConn)
        {
            boost::beast::http::async_read(
                *sslConn, buffer, *parser,
                cancellable(std::bind_front(&ConnectionInfo::afterRead, this,
                                            shared_from_this())));
        }
        else
        {
            boost::beast::http::async_read(
                *conn, buffer, *parser,
                cancellable(std::bind_front(&ConnectionInfo::afterRead, this,
                                            shared_from_this())));
        }
    }

    // NVIDIA code start
    void startStreamingResponse(
        const http::response<bmcweb::HttpBody>& response, size_t contentLength)
    {
        if (!parser)
        {
            BMCWEB_LOG_ERROR("startStreamingResponse: parser not initialised");
            return;
        }
        // Streaming uses per-chunk timeouts; cancel the read-header recv
        // timeout.
        timer.cancel();
        res.response = response;
        if (!createStreamPipe())
        {
            shutdownConn(false);
            finishRequest(false);
            return;
        }
        if (!streaming)
        {
            return;
        }
        streaming->contentLength = contentLength;
        streaming->byteCount = 0;
        if (!openStreamFdAndStart())
        {
            // Pipe setup failed before handoff, so this is not a relay
            // completion and must not also notify onRelayDone.
            shutdownConn(false);
            streaming.reset();
            finishRequest(false);
            return;
        }
        if (stopIfAborted())
        {
            return;
        }
        resetChunkStallTimer();
        startStreamingDeadline();
        scheduleStreamBodyRead();
    }

    void afterReadHeader(const std::shared_ptr<ConnectionInfo>& /*self*/,
                         const boost::beast::error_code& ec,
                         const std::size_t& bytesTransferred)
    {
        if (ec)
        {
            handleReadHeaderError(ec);
            return;
        }
        BMCWEB_LOG_DEBUG("afterReadHeader() bytes transferred: {}",
                         bytesTransferred);
        if (!parser)
        {
            BMCWEB_LOG_ERROR("afterReadHeader: parser not initialised");
            return;
        }
        const auto& response = parser->get();
        size_t contentLength = parseStreamingContentLength(response);
        auto ctIt = response.find(boost::beast::http::field::content_type);
        BMCWEB_LOG_DEBUG("afterReadHeader() content_length={} type={}",
                         contentLength,
                         ctIt != response.end() ? ctIt->value() : "(none)");
        // Route to the buffered-JSON path or the streamed-pipe path.
        bool streamResponse = shouldStreamResponse(
            response, contentLength,
            static_cast<bool>(connPolicy->invalidResp(response.result_int())));
        if (stopIfAborted())
        {
            return;
        }
        if (!streamResponse)
        {
            readJsonBody();
            return;
        }
        startStreamingResponse(response, contentLength);
    }

    bool createStreamPipe()
    {
        streaming.emplace(ioc);
        streaming->onRelayDone = onRelayDone;
        boost::system::error_code pipeEc{};
        boost::asio::connect_pipe(streaming->readPipe, streaming->writePipe,
                                  pipeEc);
        if (pipeEc)
        {
            BMCWEB_LOG_ERROR("createStreamPipe: pipe create failed: {}",
                             pipeEc.message());
            streaming.reset();
            return false;
        }
        // Expand the pipe buffer to reduce write stalls under backpressure.
        constexpr int pipeBufferSize = 1 * 1024 * 1024;
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg)
        if (::fcntl(streaming->writePipe.native_handle(), F_SETPIPE_SZ,
                    pipeBufferSize) < 0)
        {
            BMCWEB_LOG_WARNING(
                "createStreamPipe: F_SETPIPE_SZ failed, using default pipe size");
        }
        return true;
    }

    bool openStreamFdAndStart()
    {
        if (!streaming)
        {
            BMCWEB_LOG_ERROR("openStreamFdAndStart: readPipe not initialised");
            return false;
        }
        DuplicatableFileHandle dupHandle(
            ::dup(streaming->readPipe.native_handle()));
        if (!dupHandle.fileHandle.is_open())
        {
            BMCWEB_LOG_ERROR("openStreamFdAndStart: dup() failed: {}",
                             std::generic_category().message(errno));
            return false;
        }
        // Close the original read-end now that the dup'd FD is handed to the
        // HTTP/2 data source.  This makes the dup'd FD the sole reader: when
        // the downstream session closes it (client disconnect / stream cancel),
        // the kernel delivers EPIPE to writePipe immediately instead of waiting
        // for the 1 MB pipe buffer to fill up.
        boost::system::error_code closeEc;
        streaming->readPipe.close(closeEc);
        if (closeEc)
        {
            BMCWEB_LOG_WARNING(
                "openStreamFdAndStart: readPipe close failed: {}",
                closeEc.message());
        }
        res.openFd(std::move(dupHandle), bmcweb::EncodingType::Raw);
        // fstat on a pipe returns 0; set fileSize from the Content-Length
        // header so Beast emits Content-Length instead of chunked encoding.
        if (streaming->contentLength > 0)
        {
            res.response.body().setFileSize(streaming->contentLength);
        }
        // Keep attempt/streaming held, but do not invoke a member callable
        // that a reentrant response handler could destroy.
        auto responseCallback = std::move(callback);
        callback = nullptr;
        Response response = std::move(res);
        res.clear();
        if (responseCallback)
        {
            responseCallback(true, connId, response);
        }
        return true;
    }

    void resetChunkStallTimer()
    {
        if (!streaming)
        {
            return;
        }
        streaming->chunkStallTimer.cancel();
        streaming->chunkStallTimer.expires_after(std::chrono::seconds(120));
        streaming->chunkStallTimer.async_wait(
            std::bind_front(onChunkStallTimeout, attempt));
    }

    void startStreamingDeadline()
    {
        if (!streaming)
        {
            return;
        }
        streaming->streamingDeadline.cancel();
        streaming->streamingDeadline.expires_after(streamingDeadlineDuration);
        streaming->streamingDeadline.async_wait(
            std::bind_front(onStreamingDeadlineFired, attempt));
    }

    [[nodiscard]] static std::shared_ptr<std::string> drainParserBodyChunk(
        parser_type& msgParser)
    {
        auto chunk = std::make_shared<std::string>(
            std::move(msgParser.get().body().str()));
        msgParser.get().body().str().clear();
        return chunk;
    }

    void scheduleStreamBodyRead()
    {
        if (!streaming || !parser)
        {
            return;
        }
        // Drain any bytes already in the read buffer.
        if (!drainPrefetchedStreamBuffer())
        {
            scheduleStreamBodyRawRead();
        }
    }

    void scheduleStreamBodyRawRead()
    {
        if (!streaming || !parser)
        {
            return;
        }
        size_t remaining{streaming->contentLength - streaming->byteCount};
        size_t readLimit{
            std::min(buffer.max_size() - buffer.size(), remaining)};
        if (readLimit == 0)
        {
            // Buffer is full; yield so the write side can drain it.
            boost::asio::post(
                sslConn ? sslConn->get_executor() : conn->get_executor(),
                std::bind_front(
                    cancellable([self = shared_from_this()](Error ec) {
                        if (ec)
                        {
                            self->finishRelay(ec);
                            return;
                        }
                        self->scheduleStreamBodyRead();
                    }),
                    Error{}));
            return;
        }
        if (sslConn)
        {
            sslConn->async_read_some(
                buffer.prepare(readLimit),
                cancellable(
                    std::bind_front(&ConnectionInfo::afterStreamBodyRawRead,
                                    this, shared_from_this())));
        }
        else
        {
            conn->async_read_some(buffer.prepare(readLimit),
                                  cancellable(std::bind_front(
                                      &ConnectionInfo::afterStreamBodyRawRead,
                                      this, shared_from_this())));
        }
    }

    bool drainPrefetchedStreamBuffer()
    {
        if (!parser || buffer.size() == 0)
        {
            return false;
        }
        boost::beast::error_code ec{};
        size_t consumed{parser.value().put(buffer.data(), ec)};
        buffer.consume(consumed);
        if (consumed == 0 && !ec && !parser.value().is_done())
        {
            return false;
        }
        // Post to break synchronous recursion when the full body is already
        // buffered.
        boost::asio::post(
            sslConn ? sslConn->get_executor() : conn->get_executor(),
            std::bind_front(cancellable(std::bind_front(
                                &ConnectionInfo::afterStreamBodyRead, this,
                                shared_from_this())),
                            ec, consumed));
        return true;
    }

    void afterStreamBodyRawRead(const std::shared_ptr<ConnectionInfo>& self,
                                boost::beast::error_code ec, size_t bytesRead)
    {
        buffer.commit(bytesRead);
        if (!parser)
        {
            return;
        }
        boost::beast::error_code parseEc{};
        size_t consumed{parser.value().put(buffer.data(), parseEc)};
        buffer.consume(consumed);
        afterStreamBodyRead(self, parseEc.failed() ? parseEc : ec, bytesRead);
    }

    void afterStreamBodyRead(const std::shared_ptr<ConnectionInfo>& /*self*/,
                             const boost::beast::error_code& ec,
                             const std::size_t& bytesTransferred)
    {
        if (!streaming || !parser)
        {
            return;
        }
        auto& parserRef = *parser;
        if (ec && ec != boost::asio::error::eof)
        {
            BMCWEB_LOG_ERROR("afterStreamBodyRead upstream error: {} {}", ec,
                             ec.message());
            // Close write-end without flushing so the client receives a
            // short EOF it can detect, rather than silently truncated data.
            finishRelay(ec);
            return;
        }
        bool hadEof = (ec == boost::asio::error::eof);
        BMCWEB_LOG_DEBUG(
            "afterStreamBodyRead bytesTransferred={} done={} eof={}",
            bytesTransferred, parserRef.is_done(), hadEof);
        if (!hadEof)
        {
            resetChunkStallTimer();
        }
        auto chunk = drainParserBodyChunk(parserRef);
        bool done = parserRef.is_done();
        if (chunk->empty())
        {
            handleEmptyChunk(done, hadEof);
            return;
        }
        writeChunkToPipe(chunk, done, hadEof);
    }

    void handleEmptyChunk(bool done, bool hadEof)
    {
        if (!streaming)
        {
            return;
        }
        if (done || hadEof)
        {
            if (hadEof && !done)
            {
                BMCWEB_LOG_ERROR(
                    "afterStreamBodyRead: remote server closed connection "
                    "before transfer complete (EOF mid-stream), closing pipe");
            }
            finishRelay(done ? Error{} : Error(http::error::partial_message));
        }
        else
        {
            scheduleStreamBodyRead();
        }
    }

    void writeChunkToPipe(const std::shared_ptr<std::string>& chunk, bool done,
                          bool hadEof)
    {
        if (!streaming)
        {
            BMCWEB_LOG_ERROR("writeChunkToPipe: writePipe not initialised");
            return;
        }
        streaming->byteCount += chunk->size();
        boost::asio::async_write(
            streaming->writePipe, boost::asio::buffer(*chunk),
            cancellable(
                std::bind_front(&ConnectionInfo::afterChunkWrite, this,
                                shared_from_this(), chunk, done, hadEof)));
    }

    void afterChunkWrite(const std::shared_ptr<ConnectionInfo>& /*self*/,
                         const std::shared_ptr<std::string>& /*chunk*/,
                         bool done, bool hadEof,
                         boost::system::error_code writeEc,
                         size_t /*bytesWritten*/)
    {
        if (!streaming)
        {
            return;
        }
        if (writeEc)
        {
            if (writeEc == boost::system::errc::broken_pipe)
            {
                BMCWEB_LOG_ERROR(
                    "afterChunkWrite: client disconnected mid-download "
                    "(EPIPE after {} bytes); closing HMC relay",
                    streaming->byteCount);
            }
            else
            {
                BMCWEB_LOG_ERROR("afterStreamBodyRead pipe write error: {}",
                                 writeEc);
            }
            finishRelay(writeEc);
            return;
        }
        if (done || hadEof)
        {
            if (done && streaming->contentLength > 0 &&
                streaming->byteCount != streaming->contentLength)
            {
                BMCWEB_LOG_ERROR(
                    "afterStreamBodyRead: pipe byte count mismatch: "
                    "wrote {} bytes, expected {}",
                    streaming->byteCount, streaming->contentLength);
            }
            if (hadEof && !done)
            {
                BMCWEB_LOG_ERROR(
                    "afterStreamBodyRead: upstream disconnected "
                    "mid-transfer (EOF), closing pipe after flushing "
                    "last chunk");
            }
            finishRelay(done ? Error{} : Error(http::error::partial_message));
        }
        else
        {
            scheduleStreamBodyRead();
        }
    }

    static void onChunkStallTimeout(const std::shared_ptr<Attempt>& current,
                                    const boost::system::error_code& ec)
    {
        if (ec == boost::asio::error::operation_aborted || current->cancelled())
        {
            return;
        }
        if (ec)
        {
            BMCWEB_LOG_ERROR("chunk-stall async_wait failed: {}", ec.message());
        }
        BMCWEB_LOG_ERROR("Streaming stall: 120 s without data from upstream {}",
                         current->host);
        current->cancel();
    }

    static void onStreamingDeadlineFired(
        const std::shared_ptr<Attempt>& current,
        const boost::system::error_code& ec)
    {
        if (ec == boost::asio::error::operation_aborted || current->cancelled())
        {
            return;
        }
        BMCWEB_LOG_ERROR(
            "Streaming deadline ({} min) exceeded for {}, closing pipe",
            streamingDeadlineDuration.count(), current->host);
        current->cancel();
    }
    void finishRelay(Error ec = {})
    {
        // Relay failures are terminal, never a request replay. The current
        // child has retired before reaching here.
        if (ec)
        {
            shutdownConn(false);
            finishRequest(false);
            return;
        }
        doClose();
    }
    // NVIDIA code end

    void afterRead(const std::shared_ptr<ConnectionInfo>& /*self*/,
                   const boost::beast::error_code& ec,
                   const std::size_t bytesTransferred)
    {
        timer.cancel();
        if (ec && ec != boost::asio::ssl::error::stream_truncated)
        {
            BMCWEB_LOG_ERROR("recvMessage() failed: {} from {}", ec.message(),
                             host);
            // If we reused an idle pooled connection and got end-of-stream,
            // the connection went stale while sitting in the pool (e.g. HMC
            // closed it due to keep-alive timeout). Reconnect transparently
            // without counting this against maxRetryAttempts, since the
            // server never processed the request.
            if (reusedIdleConn &&
                (ec == boost::beast::http::error::end_of_stream ||
                 ec == boost::asio::error::eof))
            {
                BMCWEB_LOG_DEBUG(
                    "Stale idle connection detected for {}, reconnecting",
                    host);
                reusedIdleConn = false;
                shutdownConn(true);
                return;
            }
            state = ConnState::recvFailed;
            waitAndRetry();
            return;
        }
        BMCWEB_LOG_DEBUG("recvMessage() bytes transferred: {}",
                         bytesTransferred);
        if (!parser)
        {
            return;
        }
        BMCWEB_LOG_DEBUG("recvMessage() data: {}", parser->get().body().str());

        unsigned int respCode = parser->get().result_int();
        BMCWEB_LOG_DEBUG("recvMessage() Header Response Code: {}", respCode);

        // Handle the case of stream_truncated.  Some servers close the ssl
        // connection uncleanly, so check to see if we got a full response
        // before we handle this as an error.
        if (!parser->is_done())
        {
            state = ConnState::recvFailed;
            waitAndRetry();
            return;
        }

        // Make sure the received response code is valid as defined by
        // the associated retry policy
        parser_type& thisParser = *parser;
        Error policyError = connPolicy->invalidResp(respCode);
        if (stopIfAborted())
        {
            return;
        }
        if (policyError)
        {
            // The listener failed to receive the Sent-Event
            BMCWEB_LOG_ERROR(
                "recvMessage() Listener Failed to "
                "receive Sent-Event. Header Response Code: {} from {}",
                respCode, host);
            state = ConnState::recvFailed;
            waitAndRetry();
            return;
        }

        // Send is successful
        // Reset the counter just in case this was after retrying
        retryCount = 0;
        reusedIdleConn = false;

        // Keep the connection alive if server supports it
        // Else close the connection
        BMCWEB_LOG_DEBUG("recvMessage() keepalive : {}",
                         thisParser.keep_alive());

        // Copy the response into a Response object so that it can be
        // processed by the callback function.
        res.response = thisParser.release();
        if (callback == nullptr)
        {
            BMCWEB_LOG_ERROR("recvMessage() callback is nullptr");
        }
        if (res.response.keep_alive())
        {
            finishRequest(true);
            return;
        }
        doClose();
    }

    static void onTimeout(const std::shared_ptr<Attempt>& current,
                          const boost::system::error_code& ec)
    {
        if (current->cancelled())
        {
            return;
        }
        if (ec == boost::asio::error::operation_aborted)
        {
            BMCWEB_LOG_DEBUG(
                "async_wait failed since the operation is aborted");
            return;
        }
        if (ec)
        {
            BMCWEB_LOG_ERROR("async_wait failed: {}", ec.message());
            // If the timer fails, we need to close the socket anyway, same
            // as if it expired.
        }
        current->cancel();
    }

    void waitAndRetry()
    {
        // The failing child has retired. Detach its deadlines and preserve
        // the body needed for an allowed retry.
        resetAttempt();
        res.clear();
        if ((retryCount >= connPolicy->maxRetryAttempts) ||
            (state == ConnState::sslInitFailed))
        {
            shutdownConn(false);
            BMCWEB_LOG_ERROR("Maximum number of retries reached. {}", host);
            BMCWEB_LOG_DEBUG("Retry policy: {}", connPolicy->retryPolicyAction);

            if (connPolicy->retryPolicyAction == "TerminateAfterRetries")
            {
                // TODO: delete subscription
                state = ConnState::terminated;
            }
            if (connPolicy->retryPolicyAction == "SuspendRetries")
            {
                state = ConnState::suspended;
            }

            // We want to return a 502 to indicate there was an error with
            // the external server
            res.result(boost::beast::http::status::bad_gateway);
            // Clear req before callback: callback (via sendNext/setConnProps)
            // may enqueue a new request into req before we can clear it,
            // causing that pending request to be silently discarded.
            if (callback == nullptr)
            {
                BMCWEB_LOG_ERROR("waitAndRetry() callback is nullptr");
            }

            // Reset the retrycount to zero so that client can try
            // connecting again if needed
            retryCount = 0;
            finishRequest(false);
            return;
        }

        retryCount++;

        BMCWEB_LOG_DEBUG("Attempt retry after {} seconds. RetryCount = {}",
                         connPolicy->retryIntervalSecs.count(), retryCount);
        timer.expires_after(connPolicy->retryIntervalSecs);
        timer.async_wait(cancellable(std::bind_front(
            &ConnectionInfo::onTimerDone, this, shared_from_this())));
    }

    void onTimerDone(const std::shared_ptr<ConnectionInfo>& /*self*/,
                     const boost::system::error_code& ec)
    {
        if (ec == boost::asio::error::operation_aborted)
        {
            BMCWEB_LOG_DEBUG(
                "async_wait failed since the operation is aborted{}",
                ec.message());
        }
        else if (ec)
        {
            BMCWEB_LOG_ERROR("async_wait failed: {}", ec.message());
            // Ignore the error and continue the retry loop to attempt
            // sending the event as per the retry policy
        }

        // Let's close the connection and restart from resolve.
        shutdownConn(true);
    }

    void restartConnection()
    {
        BMCWEB_LOG_DEBUG("{}, id: {}  restartConnection", host,
                         std::to_string(connId));
        // Clear any stale bytes left in the buffer from a previous partial
        // read (e.g. a large binary body that was aborted mid-transfer).
        // Without this, the beast parser sees non-HTTP data on the next
        // async_read and fails immediately with "bad version".
        buffer.clear();
        initializeConnection(host.scheme() == "https");
        if (state == ConnState::sslInitFailed)
        {
            waitAndRetry();
            return;
        }
        doResolve();
    }

    void shutdownConn(bool retry)
    {
        boost::beast::error_code ec;
        conn->shutdown(boost::asio::ip::tcp::socket::shutdown_both, ec);
        Error ignored;
        conn->close(ignored);
        if (streaming)
        {
            streaming->writePipe.close(ignored);
            streaming->readPipe.close(ignored);
        }

        // not_connected happens sometimes so don't bother reporting it.
        if (ec && ec != boost::beast::errc::not_connected)
        {
            BMCWEB_LOG_ERROR("{}, id: {} shutdown failed: {}", host, connId,
                             ec.message());
        }
        else
        {
            BMCWEB_LOG_DEBUG("{}, id: {} closed gracefully", host, connId);
        }

        // No abnormal TLS recovery: only restartConnection creates a new
        // transport, after the previous child has actually retired.
        if (retry)
        {
            // Now let's try to resend the data
            state = ConnState::retry;
            resetAttempt();
            restartConnection();
        }
        else
        {
            state = ConnState::closed;
        }
    }

    void doClose(bool retry = false)
    {
        // Downstream must see pipe EOF before waiting for TLS close_notify.
        if (streaming)
        {
            Error ignored;
            streaming->writePipe.close(ignored);
        }
        if (!sslConn)
        {
            shutdownConn(retry);
            if (!retry)
            {
                finishRequest(false);
            }
            return;
        }

        auto& stream = *sslConn;
        resetAttempt();
        timer.expires_after(std::chrono::seconds(30));
        timer.async_wait(std::bind_front(onTimeout, attempt));
        stream.async_shutdown(
            cancellable(std::bind_front(&ConnectionInfo::afterSslShutdown, this,
                                        shared_from_this(), retry)));
    }

    void afterSslShutdown(const std::shared_ptr<ConnectionInfo>& /*self*/,
                          bool retry, const boost::system::error_code& ec)
    {
        timer.cancel();
        if (ec)
        {
            BMCWEB_LOG_ERROR("{}, id: {} shutdown failed: {}", host, connId,
                             ec.message());
        }
        else
        {
            BMCWEB_LOG_DEBUG("{}, id: {} closed gracefully", host, connId);
        }
        shutdownConn(retry);
        if (!retry)
        {
            finishRequest(false);
        }
    }

    void setCipherSuiteTLSext()
    {
        if (!sslConn)
        {
            return;
        }

        std::string hostname(host.encoded_host_address());

        // SNI is only defined for DNS names (RFC 6066)
        if (host.host_type() == boost::urls::host_type::name)
        {
            if (SSL_set_tlsext_host_name(sslConn->native_handle(),
                                         hostname.data()) == 0)
            {
                boost::beast::error_code ec{
                    static_cast<int>(::ERR_get_error()),
                    boost::asio::error::get_ssl_category()};

                BMCWEB_LOG_ERROR(
                    "SSL_set_tlsext_host_name {}, id: {} failed: {}", host,
                    connId, ec.message());
                state = ConnState::sslInitFailed;
                return;
            }
        }

        // Verify the peer certificate matches the destination hostname.
        // Without this, verify_peer only checks the chain up to a
        // trusted CA but not whether the cert was issued for this host,
        // allowing MITM with any CA-signed certificate.
        if (verifyCert != ensuressl::VerifyCertificate::NoVerify)
        {
            boost::system::error_code ec;
            sslConn->set_verify_callback(
                boost::asio::ssl::host_name_verification(hostname), ec);
            if (ec)
            {
                BMCWEB_LOG_ERROR("set_verify_callback {}, id: {} failed: {}",
                                 host, connId, ec.message());
                state = ConnState::sslInitFailed;
                return;
            }
        }
    }

    void initializeConnection(bool ssl)
    {
        // sslConn refers to the old socket: retire it before replacing conn.
        sslConn.reset();
        conn = std::make_unique<boost::asio::ip::tcp::socket>(ioc);
        state = ConnState::initialized;
        if (ssl)
        {
            std::optional<boost::asio::ssl::context> sslCtx =
                ensuressl::getSSLClientContext(verifyCert);

            if (!sslCtx)
            {
                BMCWEB_LOG_ERROR("prepareSSLContext failed - {}, id: {}", host,
                                 connId);
                // Don't retry if failure occurs while preparing SSL context
                // such as certificate is invalid or set cipher failure or
                // set host name failure etc... Setting conn state to
                // sslInitFailed and connection state will be transitioned
                // to next state depending on retry policy set by
                // subscription.
                state = ConnState::sslInitFailed;
                return;
            }
            sslConn.emplace(*conn, *sslCtx);
            setCipherSuiteTLSext();
        }
    }

  public:
    explicit ConnectionInfo(
        boost::asio::io_context& iocIn, const std::string& idIn,
        const std::shared_ptr<ConnectionPolicy>& connPolicyIn,
        const boost::urls::url_view_base& hostIn,
        ensuressl::VerifyCertificate verifyCertIn, unsigned int connIdIn) :
        subId(idIn), connPolicy(connPolicyIn), host(hostIn),
        verifyCert(verifyCertIn), connId(connIdIn), ioc(iocIn), resolver(iocIn),
        conn(std::make_unique<boost::asio::ip::tcp::socket>(iocIn)),
        timer(iocIn)
    {
        initializeConnection(host.scheme() == "https");
        BMCWEB_LOG_DEBUG("ctor ConnectionInfo");
    }
    ConnectionInfo(const ConnectionInfo&) = delete;
    ConnectionInfo& operator=(const ConnectionInfo&) = delete;
};

class ConnectionPool : public std::enable_shared_from_this<ConnectionPool>
{
  private:
    boost::asio::io_context& ioc;
    std::string id;
    std::shared_ptr<ConnectionPolicy> connPolicy;
    boost::urls::url destIP;
    std::vector<std::shared_ptr<ConnectionInfo>> connections;
    boost::container::devector<PendingRequest> requestQueue;
    ensuressl::VerifyCertificate verifyCert;

    friend class HttpClient;

    // Configure a connections's request, callback, and retry info in
    // preparation to begin sending the request
    void setConnProps(ConnectionInfo& conn)
    {
        if (requestQueue.empty())
        {
            BMCWEB_LOG_ERROR(
                "setConnProps() should not have been called when requestQueue is empty");
            return;
        }

        PendingRequest& nextReq = requestQueue.front();
        conn.req = std::move(nextReq.req);
        conn.callback = std::move(nextReq.callback);

        BMCWEB_LOG_DEBUG("Setting properties for connection {}, id: {}",
                         conn.host, conn.connId);

        // We can remove the request from the queue at this point
        requestQueue.pop_front();
    }

    // Gets called as part of callback after request is sent
    // Reuses available connections if there are any requests waiting to be sent
    void sendNext()
    {
        for (const auto& conn : connections)
        {
            if (requestQueue.empty())
            {
                return;
            }
            if (!conn || !conn->available())
            {
                continue;
            }

            BMCWEB_LOG_DEBUG(
                "{} requests remaining in queue for {}, reusing connection {}",
                requestQueue.size(), destIP, conn->connId);

            setConnProps(*conn);
            conn->startRequest(conn->state == ConnState::idle);
        }
    }

    void sendData(std::string&& data, const boost::urls::url_view_base& destUri,
                  const boost::beast::http::fields& httpHeader,
                  const boost::beast::http::verb verb,
                  const std::function<void(Response&)>& resHandler)
    {
        // Construct the request to be sent
        boost::beast::http::request<bmcweb::HttpBody> thisReq(
            verb, destUri.encoded_target(), 11, "", httpHeader);
        thisReq.set(boost::beast::http::field::host,
                    destUri.encoded_host_address());
        thisReq.keep_alive(true);
        thisReq.body().str() = std::move(data);
        thisReq.prepare_payload();
        auto cb = std::bind_front(&ConnectionPool::afterSendData,
                                  weak_from_this(), resHandler);
        // Reuse an existing connection if one is available
        for (unsigned int i = 0; i < connections.size(); i++)
        {
            auto conn = connections[i];
            if (requestQueue.empty() && conn->available())
            {
                conn->req = std::move(thisReq);
                conn->callback = std::move(cb);
                std::string commonMsg = std::format("{} from pool {}", i, id);

                if (conn->state == ConnState::idle)
                {
                    BMCWEB_LOG_DEBUG("Grabbing idle connection {}", commonMsg);
                    conn->startRequest(true);
                }
                else
                {
                    BMCWEB_LOG_DEBUG("Reusing existing connection {}",
                                     commonMsg);
                    conn->startRequest();
                }
                return;
            }
        }

        // All connections in use so create a new connection or add request
        // to the queue
        if (connections.size() < connPolicy->maxConnections)
        {
            BMCWEB_LOG_DEBUG("Adding new connection to pool {}", id);
            auto conn = addConnection();
            conn->req = std::move(thisReq);
            conn->callback = std::move(cb);
            conn->startRequest();
        }
        else if (requestQueue.size() < maxRequestQueueSize)
        {
            BMCWEB_LOG_DEBUG("Max pool size reached. Adding data to queue {}",
                             id);
            requestQueue.emplace_back(std::move(thisReq), std::move(cb));
        }
        else
        {
            // If we can't buffer the request then we should let the
            // callback handle a 429 Too Many Requests dummy response
            BMCWEB_LOG_ERROR("{} request queue full.  Dropping request.", id);
            Response dummyRes;
            dummyRes.result(boost::beast::http::status::too_many_requests);
            resHandler(dummyRes);
        }
    }

    // Callback to be called once the request has been sent
    static void afterSendData(const std::weak_ptr<ConnectionPool>& weakSelf,
                              const std::function<void(Response&)>& resHandler,
                              bool /*keepAlive*/, uint32_t /*connId*/,
                              Response& res)
    {
        // Allow provided callback to perform additional processing of the
        // request
        resHandler(res);

        // If requests remain in the queue then we want to reuse an available
        // connection to send the next request
        std::shared_ptr<ConnectionPool> self = weakSelf.lock();
        if (!self)
        {
            BMCWEB_LOG_CRITICAL("{} Failed to capture connection",
                                logPtr(self.get()));
            return;
        }

        self->sendNext();
    }

    std::shared_ptr<ConnectionInfo>& addConnection()
    {
        unsigned int newId = static_cast<unsigned int>(connections.size());

        auto& ret = connections.emplace_back(std::make_shared<ConnectionInfo>(
            ioc, id, connPolicy, destIP, verifyCert, newId));

        // NVIDIA code starts for streaming
        ret->onRelayDone = [weakPool = weak_from_this()]() {
            if (auto pool = weakPool.lock())
            {
                pool->sendNext();
            }
        };
        // NVIDIA code ends for streaming

        BMCWEB_LOG_DEBUG("Added connection {} to pool {}",
                         connections.size() - 1, id);

        return ret;
    }

  public:
    explicit ConnectionPool(
        boost::asio::io_context& iocIn, const std::string& idIn,
        const std::shared_ptr<ConnectionPolicy>& connPolicyIn,
        const boost::urls::url_view_base& destIPIn,
        ensuressl::VerifyCertificate verifyCertIn) :
        ioc(iocIn), id(idIn), connPolicy(connPolicyIn), destIP(destIPIn),
        verifyCert(verifyCertIn)
    {
        BMCWEB_LOG_DEBUG("Initializing connection pool for {}", id);

        // Initialize the pool with a single connection
        addConnection();
    }

    // Check whether all connections are terminated
    bool areAllConnectionsTerminated()
    {
        if (connections.empty())
        {
            BMCWEB_LOG_DEBUG("There are no connections for pool id:{}", id);
            return false;
        }
        for (const auto& conn : connections)
        {
            if (conn != nullptr && conn->state != ConnState::terminated)
            {
                BMCWEB_LOG_DEBUG(
                    "Not all connections of pool id:{} are terminated", id);
                return false;
            }
        }
        BMCWEB_LOG_INFO("All connections of pool id:{} are terminated", id);
        return true;
    }
};

class HttpClient
{
  private:
    std::unordered_map<std::string, std::shared_ptr<ConnectionPool>>
        connectionPools;

    // reference_wrapper here makes HttpClient movable
    std::reference_wrapper<boost::asio::io_context> ioc;
    std::shared_ptr<ConnectionPolicy> connPolicy;

    // Used as a dummy callback by sendData() in order to call
    // sendDataWithCallback()
    static void genericResHandler(const Response& res)
    {
        BMCWEB_LOG_DEBUG("Response handled with return code: {}",
                         res.resultInt());
    }

  public:
    HttpClient() = delete;
    explicit HttpClient(boost::asio::io_context& iocIn,
                        const std::shared_ptr<ConnectionPolicy>& connPolicyIn) :
        ioc(iocIn), connPolicy(connPolicyIn)
    {}

    HttpClient(const HttpClient&) = delete;
    HttpClient& operator=(const HttpClient&) = delete;
    HttpClient(HttpClient&& client) = default;
    HttpClient& operator=(HttpClient&& client) = default;
    ~HttpClient() = default;

    // Send a request to destIP where additional processing of the
    // result is not required
    void sendData(std::string&& data, const boost::urls::url_view_base& destUri,
                  ensuressl::VerifyCertificate verifyCert,
                  const boost::beast::http::fields& httpHeader,
                  const boost::beast::http::verb verb)
    {
        const std::function<void(Response&)> cb = genericResHandler;
        sendDataWithCallback(std::move(data), destUri, verifyCert, httpHeader,
                             verb, cb);
    }

    // Send request to destIP and use the provided callback to
    // handle the response
    void sendDataWithCallback(std::string&& data,
                              const boost::urls::url_view_base& destUrl,
                              ensuressl::VerifyCertificate verifyCert,
                              const boost::beast::http::fields& httpHeader,
                              const boost::beast::http::verb verb,
                              const std::function<void(Response&)>& resHandler)
    {
        std::string_view verify = "ssl_verify";
        if (verifyCert == ensuressl::VerifyCertificate::NoVerify)
        {
            verify = "ssl no verify";
        }
        std::string clientKey =
            std::format("{}{}://{}", verify, destUrl.scheme(),
                        destUrl.encoded_host_and_port());
        auto pool = connectionPools.try_emplace(clientKey);
        if (pool.first->second == nullptr)
        {
            pool.first->second = std::make_shared<ConnectionPool>(
                ioc, clientKey, connPolicy, destUrl, verifyCert);
        }
        // Send the data using either the existing connection pool or the
        // newly created connection pool
        pool.first->second->sendData(std::move(data), destUrl, httpHeader, verb,
                                     resHandler);
    }

    // Test whether all connections are terminated (after MaxRetryAttempts)
    bool isTerminated()
    {
        for (const auto& pool : connectionPools)
        {
            if (pool.second != nullptr &&
                !pool.second->areAllConnectionsTerminated())
            {
                BMCWEB_LOG_DEBUG(
                    "Not all of client connections are terminated");
                return false;
            }
        }
        BMCWEB_LOG_DEBUG("All client connections are terminated");
        return true;
    }
};
} // namespace crow
