// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright OpenBMC Authors
#pragma once
#include "bmcweb_config.h"

#include "async_resp.hpp"
#include "authentication.hpp"
#include "complete_response_fields.hpp"
#include "forward_unauthorized.hpp"
#include "http_body.hpp"
#include "http_body_limits.hpp"
#include "http_connect_types.hpp"
#include "http_request.hpp"
#include "http_response.hpp"
#include "logging.hpp"
#include "nvidia_persistent_data.hpp"
#include "utility.hpp"

// NOLINTNEXTLINE(misc-include-cleaner)
#include "nghttp2_adapters.hpp"
#include "sessions.hpp"

#include <nghttp2/nghttp2.h>
#include <unistd.h>

#include <boost/asio/buffer.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/posix/stream_descriptor.hpp>
#include <boost/asio/ssl/error.hpp>
#include <boost/asio/ssl/stream.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/beast/core/error.hpp>
#include <boost/beast/http/field.hpp>
#include <boost/beast/http/fields.hpp>
#include <boost/beast/http/message.hpp>
#include <boost/beast/http/status.hpp>
#include <boost/beast/http/verb.hpp>
#include <boost/optional/optional.hpp>
#include <boost/system/error_code.hpp>
#include <boost/url/url_view.hpp>

#include <array>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace crow
{

// Total number of simultaneous connections, shared between HTTP/1.1
// Connection (http_connection.hpp) and HTTP2Connection. A function-local
// static (rather than a namespace-scope variable) guarantees a single
// instance even though this header is included by multiple translation
// units.
inline int& getConnectionCount()
{
    static int count = 0;
    return count;
}

enum class DeadlineTimerType
{
    Default,
    Keepalive,
    Multipart,
};

// headersRejected and bodyRejected used to be two separate bools, but the
// stream can only be rejected once (whichever check runs first short-
// circuits the other), so they are mutually exclusive in practice. One
// enum says that directly instead of relying on callers to keep two bools
// in sync.
enum class RejectionReason : uint8_t
{
    none,
    headers,
    body,
};

struct Http2StreamData
{
    std::shared_ptr<Request> req = std::make_shared<Request>();
    std::optional<bmcweb::HttpBody::reader> reqReader;
    std::string accept;
    std::string acceptEnc;
    boost::optional<uint64_t> contentLength;
    Response res;
    std::optional<bmcweb::HttpBody::writer> writer;
    bool valid = true;
    // Nvidia code starts here
    std::shared_ptr<bmcweb::AsyncResp> headersAsyncResp;
    // Defer body reads until handleHeaders() completes (mirrors HTTP/1.1
    // afterHeadersComplete).  Only data that arrives during the async
    // privilege check is buffered here, not the full upload.
    bool bodyReadPending = false;
    bool isStreamInput = false;
    // Set once when multipart callbacks are detected in
    // onHeadersHandlerComplete() and held until the stream closes. Durable,
    // unlike req->req.body().multipartParserCallbacks, which is moved out
    // (and reset) by HttpBody::reader::init() on the first body chunk.
    bool multipartActive = false;
    // none until the headers-phase privilege check or the body reader
    // (init()/put()/the per-stream byte limit) rejects the stream; stays
    // whichever of the two fires first.
    RejectionReason rejected = RejectionReason::none;
    // Running total of DATA bytes received on this stream, checked against
    // bodyLimit since Content-Length can be missing or under-declared.
    uint64_t bodyBytesReceived = 0;
    uint64_t bodyLimit = httpReqBodyLimit;
    bool endStreamPending = false;
    std::vector<uint8_t> pendingBodyData;
    // 15-min hard cap for fd-backed streaming responses.
    std::optional<boost::asio::steady_timer> streamAbortTimer;
    // Armed on EAGAIN; fires resumeData() when pipe data is available.
    std::optional<boost::asio::posix::stream_descriptor> watchSd;
    // NVIDIA code end
};

template <typename Adaptor, typename Handler>
class HTTP2Connection :
    public std::enable_shared_from_this<HTTP2Connection<Adaptor, Handler>>
{
    using self_type = HTTP2Connection<Adaptor, Handler>;
    static constexpr size_t frameSize = 65536;

  public:
    HTTP2Connection(
        boost::asio::ssl::stream<Adaptor>&& adaptorIn, Handler* handlerIn,
        std::function<std::string()>& getCachedDateStrF, HttpType httpTypeIn,
        std::shared_ptr<persistent_data::MtlsSessionGuard> mtlsGuardIn,
        boost::asio::ip::address ipIn) :
        httpType(httpTypeIn), adaptor(std::move(adaptorIn)),
        ngSession(initializeNghttp2Session()), handler(handlerIn),
        ip(std::move(ipIn)), getCachedDateStr(getCachedDateStrF),
        mtlsGuard(std::move(mtlsGuardIn)), timer(adaptor.get_executor())
    {
        getConnectionCount()++;
    }

    ~HTTP2Connection()
    {
        cancelDeadlineTimer();
        getConnectionCount()--;
    }

    HTTP2Connection(const HTTP2Connection&) = delete;
    HTTP2Connection(HTTP2Connection&&) = delete;
    HTTP2Connection& operator=(const HTTP2Connection&) = delete;
    HTTP2Connection& operator=(HTTP2Connection&&) = delete;

    void start()
    {
        // Create the control stream
        streams[0];

        if (sendServerConnectionHeader() != 0)
        {
            BMCWEB_LOG_ERROR("send_server_connection_header failed");
            return;
        }
        readClientIp();
        startDeadline(DeadlineTimerType::Keepalive);
        doRead();
    }

    void startFromSettings(std::string_view http2UpgradeSettings)
    {
        int ret = ngSession.sessionUpgrade2(http2UpgradeSettings,
                                            false /*head_request*/);
        if (ret != 0)
        {
            BMCWEB_LOG_ERROR("Failed to load upgrade header");
            return;
        }
        // Create the control stream
        streams[0];

        if (sendServerConnectionHeader() != 0)
        {
            BMCWEB_LOG_ERROR("send_server_connection_header failed");
            return;
        }
        readClientIp();
        startDeadline(DeadlineTimerType::Keepalive);
        doRead();
    }

    int sendServerConnectionHeader()
    {
        BMCWEB_LOG_DEBUG("send_server_connection_header()");

        uint32_t maxStreams = 4;

        // Both of these settings were found experimentally to allow a single
        // fast stream to upload at a rate equivalent to http1.1  They will
        // likely be tuned in the future.
        uint32_t maxFrameSize = 1 << 14;
        uint32_t windowSize = 1 << 20;
        std::array<nghttp2_settings_entry, 4> iv = {{
            {NGHTTP2_SETTINGS_MAX_CONCURRENT_STREAMS, maxStreams},
            {NGHTTP2_SETTINGS_ENABLE_PUSH, 0},
            // Set an approximately 1MB window size
            {NGHTTP2_SETTINGS_INITIAL_WINDOW_SIZE, windowSize},
            {NGHTTP2_SETTINGS_MAX_FRAME_SIZE, maxFrameSize},
        }};
        if (ngSession.setLocalWindowSize(NGHTTP2_FLAG_NONE, 0, 1 << 20) != 0)
        {
            BMCWEB_LOG_ERROR("Failed to set local window size");
        }
        int rv = ngSession.submitSettings(iv);
        if (rv != 0)
        {
            BMCWEB_LOG_ERROR("Fatal error: {}", nghttp2_strerror(rv));
            return -1;
        }
        writeBuffer();
        return 0;
    }

    // NVIDIA code start
    // Resumes a DEFERRED stream when the pipe signals more data is available.
    static bool onDataReady(const std::weak_ptr<self_type>& selfWeak,
                            int32_t streamId, boost::system::error_code ec)
    {
        auto s = selfWeak.lock();
        if (!s)
        {
            return false;
        }
        if (ec == boost::asio::error::operation_aborted)
        {
            return false;
        }
        if (ec)
        {
            BMCWEB_LOG_ERROR("body data-ready notifier error: {}", ec);
            s->ngSession.resumeData(streamId);
            s->writeBuffer();
            return false;
        }
        s->ngSession.resumeData(streamId);
        s->writeBuffer();
        return true;
    }
    // NVIDIA code end

    static ssize_t fileReadCallback(
        nghttp2_session* /* session */, int32_t streamId, uint8_t* buf,
        size_t length, uint32_t* dataFlags, nghttp2_data_source* /*source*/,
        void* userPtr)
    {
        self_type& self = userPtrToSelf(userPtr);

        auto streamIt = self.streams.find(streamId);
        if (streamIt == self.streams.end())
        {
            return NGHTTP2_ERR_TEMPORAL_CALLBACK_FAILURE;
        }
        Http2StreamData& stream = streamIt->second;
        BMCWEB_LOG_DEBUG("File read callback length: {}", length);
        if (!stream.writer)
        {
            return NGHTTP2_ERR_TEMPORAL_CALLBACK_FAILURE;
        }
        boost::beast::error_code ec;
        boost::optional<std::pair<boost::asio::const_buffer, bool>> out =
            stream.writer->getWithMaxSize(ec, length);
        if (ec)
        {
            // NVIDIA code start
            if (ec == boost::system::errc::operation_would_block ||
                ec == boost::system::errc::resource_unavailable_try_again)
            {
                BMCWEB_LOG_DEBUG(
                    "fileReadCallback: no body data ready, deferring "
                    "stream {}",
                    streamId);
                if (!stream.watchSd)
                {
                    int pipeFd =
                        stream.res.response.body().file().native_handle();
                    int watchFd = ::dup(pipeFd);
                    if (watchFd < 0)
                    {
                        BMCWEB_LOG_ERROR(
                            "dup() failed for pipe fd {}: {}", pipeFd,
                            std::generic_category().message(errno));
                        return NGHTTP2_ERR_TEMPORAL_CALLBACK_FAILURE;
                    }
                    stream.watchSd.emplace(self.adaptor.get_executor(),
                                           watchFd);
                    stream.watchSd->async_wait(
                        boost::asio::posix::stream_descriptor::wait_read,
                        [selfWeak = self.weak_from_this(),
                         streamId](boost::system::error_code waitEc) {
                            auto s = selfWeak.lock();
                            if (!s)
                            {
                                return;
                            }
                            auto it = s->streams.find(streamId);
                            if (it != s->streams.end())
                            {
                                it->second.watchSd.reset();
                            }
                            onDataReady(selfWeak, streamId, waitEc);
                        });
                }
                return NGHTTP2_ERR_DEFERRED;
            }
            // NVIDIA code end
            BMCWEB_LOG_CRITICAL("Failed to get buffer: {}", ec);
            return NGHTTP2_ERR_TEMPORAL_CALLBACK_FAILURE;
        }
        if (!out)
        {
            BMCWEB_LOG_ERROR("Empty file, setting EOF");
            *dataFlags |= NGHTTP2_DATA_FLAG_EOF;
            return 0;
        }

        BMCWEB_LOG_DEBUG("Send chunk of size: {}", out->first.size());
        if (length < out->first.size())
        {
            BMCWEB_LOG_CRITICAL(
                "Buffer overflow that should never happen happened");
            // Should never happen because of length limit on get() above
            return NGHTTP2_ERR_TEMPORAL_CALLBACK_FAILURE;
        }
        boost::asio::mutable_buffer writeableBuf(buf, length);
        BMCWEB_LOG_DEBUG("Copying {} bytes to buf", out->first.size());
        size_t copied = boost::asio::buffer_copy(writeableBuf, out->first);
        if (copied != out->first.size())
        {
            BMCWEB_LOG_ERROR(
                "Couldn't copy all {} bytes into buffer, only copied {}",
                out->first.size(), copied);
            return NGHTTP2_ERR_TEMPORAL_CALLBACK_FAILURE;
        }

        if (!out->second)
        {
            BMCWEB_LOG_DEBUG("Setting EOF flag");
            *dataFlags |= NGHTTP2_DATA_FLAG_EOF;
        }
        return static_cast<ssize_t>(copied);
    }

    nghttp2_nv headerFromStringViews(std::string_view name,
                                     std::string_view value, uint8_t flags)
    {
        uint8_t* nameData = std::bit_cast<uint8_t*>(name.data());
        uint8_t* valueData = std::bit_cast<uint8_t*>(value.data());
        return {nameData, valueData, name.size(), value.size(), flags};
    }

    int sendResponse(Response& completedRes, int32_t streamId)
    {
        BMCWEB_LOG_DEBUG("send_response stream_id:{}", streamId);

        auto it = streams.find(streamId);
        if (it == streams.end())
        {
            // The peer already reset or closed this stream.
            BMCWEB_LOG_DEBUG("Dropping response for closed stream {}",
                             streamId);
            return 0;
        }
        Http2StreamData& stream = it->second;
        Response& res = stream.res;
        res = std::move(completedRes);

        completeResponseFields(stream.accept, stream.acceptEnc, res);
        res.addHeader(boost::beast::http::field::date, getCachedDateStr());
        boost::urls::url_view urlView;
        if (stream.req != nullptr)
        {
            urlView = stream.req->url();
        }
        res.preparePayload(urlView);

        boost::beast::http::fields& fields = res.fields();
        std::string code = std::to_string(res.resultInt());
        std::vector<nghttp2_nv> hdr;
        hdr.emplace_back(
            headerFromStringViews(":status", code, NGHTTP2_NV_FLAG_NONE));
        for (const boost::beast::http::fields::value_type& header : fields)
        {
            hdr.emplace_back(headerFromStringViews(
                header.name_string(), header.value(), NGHTTP2_NV_FLAG_NONE));
        }
        http::response<bmcweb::HttpBody>& fbody = res.response;
        stream.writer.emplace(fbody.base(), fbody.body());

        // NVIDIA code start
        // Abort streaming after 15 minutes to resist slow-read attacks.
        if (fbody.body().file().is_open())
        {
            static constexpr std::chrono::minutes streamAbortTimeout{15};
            stream.streamAbortTimer.emplace(adaptor.get_executor());
            stream.streamAbortTimer->expires_after(streamAbortTimeout);
            stream.streamAbortTimer->async_wait(
                [weakSelf = weak_from_this(),
                 streamId](boost::system::error_code ec) {
                    auto self = weakSelf.lock();
                    if (!self)
                    {
                        return;
                    }
                    self->onStreamAbortTimer(streamId, ec);
                });
        }
        // NVIDIA code end

        nghttp2_data_provider dataPrd{
            .source = {.fd = 0},
            .read_callback = fileReadCallback,
        };

        int rv = ngSession.submitResponse(streamId, hdr, &dataPrd);
        if (rv != 0)
        {
            BMCWEB_LOG_ERROR("Fatal error: {}", nghttp2_strerror(rv));
            close();
            return -1;
        }
        writeBuffer();

        return 0;
    }

    nghttp2_session initializeNghttp2Session()
    {
        nghttp2_session_callbacks callbacks;
        callbacks.setOnFrameRecvCallback(onFrameRecvCallbackStatic);
        callbacks.setOnStreamCloseCallback(onStreamCloseCallbackStatic);
        callbacks.setOnHeaderCallback(onHeaderCallbackStatic);
        callbacks.setOnBeginHeadersCallback(onBeginHeadersCallbackStatic);
        callbacks.setOnDataChunkRecvCallback(onDataChunkRecvStatic);

        nghttp2_session session(callbacks);
        session.setUserData(this);

        return session;
    }

    // Nvidia code starts here
    int onHeadersFrameComplete(int32_t streamId)
    {
        BMCWEB_LOG_DEBUG("onHeadersFrameComplete streamId:{}", streamId);
        // Nvidia code ends here

        auto it = streams.find(streamId);
        if (it == streams.end())
        {
            close();
            return -1;
        }
        // Nvidia code starts here
        Http2StreamData& stream = it->second;

        if (!stream.valid)
        {
            return 0;
        }

        Request& thisReq = *stream.req;
        using boost::beast::http::field;
        stream.accept = thisReq.getHeaderValue(field::accept);
        stream.acceptEnc = thisReq.getHeaderValue(field::accept_encoding);
        thisReq.ipAddress = ip;

        if constexpr (!BMCWEB_INSECURE_DISABLE_AUTH)
        {
            thisReq.mtlsGuard = mtlsGuard;
            thisReq.session = crow::authentication::authenticate(
                ip, stream.res, thisReq.method(), thisReq.req,
                mtlsGuard != nullptr ? mtlsGuard->session() : nullptr);
        }

        stream.bodyLimit = getBodyLimit(thisReq);

        auto headersAsyncResp = std::make_shared<bmcweb::AsyncResp>();
        stream.headersAsyncResp = headersAsyncResp;
        stream.bodyReadPending = true;
        if constexpr (!BMCWEB_INSECURE_DISABLE_AUTH)
        {
            if (!crow::authentication::isOnAllowlist(thisReq.url().path(),
                                                     thisReq.method()) &&
                thisReq.session == nullptr)
            {
                BMCWEB_LOG_WARNING("Authentication failed");
                if (!handler->handleAuthFailed(stream.req, headersAsyncResp))
                {
                    forward_unauthorized::sendUnauthorized(
                        thisReq.url().encoded_path(),
                        thisReq.getHeaderValue("X-Requested-With"),
                        thisReq.getHeaderValue("Accept"),
                        headersAsyncResp->res);
                }
                stream.rejected = RejectionReason::headers;
                onHeadersHandlerComplete(streamId);
                return 0;
            }
        }
        handler->handleHeaders(stream.req, headersAsyncResp,
                               [weakSelf = weak_from_this(), streamId]() {
                                   if (auto self = weakSelf.lock())
                                   {
                                       self->onHeadersHandlerComplete(streamId);
                                   }
                               });
        return 0;
    }

    void onHeadersHandlerComplete(int32_t streamId)
    {
        auto it = streams.find(streamId);
        if (it == streams.end())
        {
            return;
        }
        Http2StreamData& stream = it->second;

        const bool hasMultipartCallbacks =
            stream.req && stream.req->req.body().multipartParserCallbacks;
        if (stream.headersAsyncResp)
        {
            const boost::beast::http::status_class responseClass =
                boost::beast::http::to_status_class(
                    stream.headersAsyncResp->res.result());
            if (responseClass ==
                    boost::beast::http::status_class::client_error ||
                responseClass == boost::beast::http::status_class::server_error)
            {
                stream.rejected = RejectionReason::headers;
            }
        }
        // rejected can only be none or headers here: body is set from
        // body-data processing, which onHeadersHandlerComplete() always
        // runs before (bodyReadPending isn't cleared until the end of
        // this function).
        if (stream.rejected == RejectionReason::none && hasMultipartCallbacks)
        {
            stream.isStreamInput = true;
            stream.multipartActive = true;
        }

        if (stream.isStreamInput || stream.rejected == RejectionReason::headers)
        {
            if (stream.headersAsyncResp)
            {
                stream.headersAsyncResp->res.setCompleteRequestHandler(
                    [weakSelf = weak_from_this(),
                     streamId](Response& completedRes) {
                        if (auto self = weakSelf.lock())
                        {
                            if (self->sendResponse(completedRes, streamId) != 0)
                            {
                                self->close();
                            }
                        }
                    });
            }
        }
        stream.headersAsyncResp.reset();
        stream.bodyReadPending = false;

        if (stream.rejected == RejectionReason::headers)
        {
            stream.pendingBodyData.clear();
            stream.endStreamPending = false;
            return;
        }

        if (!stream.pendingBodyData.empty())
        {
            if (processBodyData(streamId, stream.pendingBodyData.data(),
                                stream.pendingBodyData.size()) != 0)
            // Nvidia code ends here
            {
                close();
                // Nvidia code starts here
                return;
            }
            stream.pendingBodyData.clear();
        }

        if (stream.endStreamPending)
        {
            if (finishStreamBody(streamId) != 0)
            {
                close();
            }
        }
    }
    // Nvidia code ends here

    static void afterCompleteRequest(const std::weak_ptr<self_type>& weakSelf,
                                     int32_t streamId, Response& completeRes)
    {
        BMCWEB_LOG_DEBUG("res.completeRequestHandler called");
        std::shared_ptr<self_type> self = weakSelf.lock();
        if (self == nullptr)
        {
            return;
        }
        if (self->sendResponse(completeRes, streamId) != 0)
        {
            self->close();
        }
    }

    int onRequestRecv(int32_t streamId)
    {
        BMCWEB_LOG_DEBUG("onRequestRecv streamId:{}", streamId);

        auto it = streams.find(streamId);
        if (it == streams.end())
        {
            close();
            return -1;
        }
        if (it->second.bodyReadPending)
        {
            it->second.endStreamPending = true;
            return 0;
        }
        if (it->second.rejected != RejectionReason::none)
        {
            // rejectStreamBody() already sent RST_STREAM; don't let the
            // END_STREAM frame for a rejected body reach handler->handle().
            return 0;
        }
        if (finishStreamBody(streamId) != 0)
        {
            close();
            return NGHTTP2_ERR_TEMPORAL_CALLBACK_FAILURE;
        }

        // streamInput routes have already sent their response (via multipart
        // callbacks or the headers-phase rejection path above).
        if (it->second.isStreamInput)
        {
            return 0;
        }

        // Nvidia code ends here
        Request& thisReq = *it->second.req;
        using boost::beast::http::field;
        it->second.accept = thisReq.getHeaderValue(field::accept);
        it->second.acceptEnc = thisReq.getHeaderValue(field::accept_encoding);
        thisReq.ipAddress = ip;

        BMCWEB_LOG_DEBUG("Handling {} \"{}\"", logPtr(&thisReq),
                         thisReq.url().encoded_path());

        Response& thisRes = it->second.res;

        thisRes.setCompleteRequestHandler(std::bind_front(
            &self_type::afterCompleteRequest, weak_from_this(), streamId));

        auto asyncResp =
            std::make_shared<bmcweb::AsyncResp>(std::move(it->second.res));
        asyncResp->res.markSentToClient();
        if (!it->second.valid)
        {
            asyncResp->res.result(boost::beast::http::status::bad_request);
            return 0;
        }
        if constexpr (!BMCWEB_INSECURE_DISABLE_AUTH)
        {
            thisReq.mtlsGuard = mtlsGuard;
            thisReq.session = authentication::authenticate(
                ip, asyncResp->res, thisReq.method(), thisReq.req,
                mtlsGuard != nullptr ? mtlsGuard->session() : nullptr);
            if (!authentication::isOnAllowlist(thisReq.url().path(),
                                               thisReq.method()) &&
                thisReq.session == nullptr)
            {
                BMCWEB_LOG_WARNING("Authentication failed");
                if (!handler->handleAuthFailed(it->second.req, asyncResp))
                {
                    forward_unauthorized::sendUnauthorized(
                        thisReq.url().encoded_path(),
                        thisReq.getHeaderValue("X-Requested-With"),
                        thisReq.getHeaderValue("Accept"), asyncResp->res);
                }
                return 0;
            }
        }
        std::string_view expectedEtag =
            thisReq.getHeaderValue(boost::beast::http::field::if_none_match);
        BMCWEB_LOG_DEBUG("Setting expected etag {}", expectedEtag);
        if (!expectedEtag.empty())
        {
            asyncResp->res.setExpectedEtag(expectedEtag);
        }
        it->second.req->ipAddress = ip;
        handler->handle(it->second.req, asyncResp);
        return 0;
    }

    int onDataChunkRecvCallback(uint8_t /*flags*/, int32_t streamId,
                                const uint8_t* data, size_t len)
    {
        auto thisStream = streams.find(streamId);
        if (thisStream == streams.end())
        {
            BMCWEB_LOG_ERROR("Unknown stream{}", streamId);
            close();
            return -1;
        }

        // Nvidia code starts here
        if (thisStream->second.rejected != RejectionReason::none)
        {
            return 0;
        }
        Http2StreamData& streamData = thisStream->second;
        // Same limits as HTTP/1.1, including the logged out limit.
        if (len > streamData.bodyLimit ||
            streamData.bodyBytesReceived > streamData.bodyLimit - len)
        {
            BMCWEB_LOG_WARNING(
                "Stream {} body exceeds limit of {} bytes, resetting", streamId,
                streamData.bodyLimit);
            rejectStreamBody(streamId, streamData);
            return 0;
        }
        streamData.bodyBytesReceived += len;

        if (thisStream->second.bodyReadPending)
        {
            std::vector<uint8_t>& pending = thisStream->second.pendingBodyData;
            const std::span<const uint8_t> chunk(data, len);
            pending.insert(pending.end(), chunk.begin(), chunk.end());
            return 0;
        }

        return processBodyData(streamId, data, len);
    }

    int processBodyData(int32_t streamId, const uint8_t* data, size_t len)
    {
        auto thisStream = streams.find(streamId);
        if (thisStream == streams.end())
        {
            BMCWEB_LOG_ERROR("Unknown stream{}", streamId);
            return -1;
        }

        // Nvidia code ends here
        std::optional<bmcweb::HttpBody::reader>& reqReader =
            thisStream->second.reqReader;
        if (!reqReader)
        {
            Request::Body& req = thisStream->second.req->req;
            reqReader.emplace(req.base(), req.body());
            boost::beast::error_code initEc;
            reqReader->init(thisStream->second.contentLength, initEc);
            if (initEc)
            {
                BMCWEB_LOG_CRITICAL("Failed to initialize payload");
                rejectStreamBody(streamId, thisStream->second);
                return 0;
            }
        }
        boost::beast::error_code ec;
        reqReader->put(boost::asio::const_buffer(data, len), ec);
        if (ec)
        {
            BMCWEB_LOG_CRITICAL("Failed to write payload");
            rejectStreamBody(streamId, thisStream->second);
            return 0;
        }
        return 0;
    }

    // Nvidia code starts here
    static uint64_t getBodyLimit(const Request& req)
    {
        if constexpr (!BMCWEB_INSECURE_DISABLE_AUTH)
        {
            if (persistent_data::nvidia::getConfig().isTLSAuthEnabled() &&
                req.session == nullptr)
            {
                return loggedOutPostBodyLimit;
            }
        }
        if (req.getHeaderValue(boost::beast::http::field::content_type)
                .starts_with("multipart/form-data"))
        {
            return multipartBodyLimit;
        }
        return httpReqBodyLimit;
    }

    void rejectStreamBody(int32_t streamId, Http2StreamData& stream)
    {
        stream.rejected = RejectionReason::body;
        stream.pendingBodyData.clear();
        stream.pendingBodyData.shrink_to_fit();
        stream.endStreamPending = false;
        // Callback return code alone doesn't reset the stream.
        ngSession.submitRstStream(streamId, NGHTTP2_CANCEL);
    }

    int finishStreamBody(int32_t streamId)
    {
        auto it = streams.find(streamId);
        if (it == streams.end())
        {
            return -1;
        }
        it->second.endStreamPending = false;

        std::optional<bmcweb::HttpBody::reader>& reqReader =
            it->second.reqReader;
        if (!reqReader)
        {
            return 0;
        }
        boost::beast::error_code ec;
        reqReader->finish(ec);
        if (ec)
        {
            BMCWEB_LOG_CRITICAL("Failed to finalize payload");
            return NGHTTP2_ERR_TEMPORAL_CALLBACK_FAILURE;
        }
        return 0;
    }

    // Nvidia code ends here
    static int onDataChunkRecvStatic(
        nghttp2_session* /* session */, uint8_t flags, int32_t streamId,
        const uint8_t* data, size_t len, void* userData)
    {
        BMCWEB_LOG_DEBUG("onDataChunkRecvStatic");
        if (userData == nullptr)
        {
            BMCWEB_LOG_CRITICAL("user data was null?");
            return NGHTTP2_ERR_CALLBACK_FAILURE;
        }
        return userPtrToSelf(userData).onDataChunkRecvCallback(
            flags, streamId, data, len);
    }

    int onFrameRecvCallback(const nghttp2_frame& frame)
    {
        BMCWEB_LOG_DEBUG("frame type {}", static_cast<int>(frame.hd.type));
        switch (frame.hd.type)
        {
            case NGHTTP2_DATA:
                if ((frame.hd.flags & NGHTTP2_FLAG_END_STREAM) != 0)
                {
                    return onRequestRecv(frame.hd.stream_id);
                }
                break;
                // Nvidia code starts here
            case NGHTTP2_HEADERS:
                if ((frame.hd.flags & NGHTTP2_FLAG_END_STREAM) != 0)
                {
                    return onRequestRecv(frame.hd.stream_id);
                }
                return onHeadersFrameComplete(frame.hd.stream_id);
                // Nvidia code ends here
            default:
                break;
        }
        return 0;
    }

    static int onFrameRecvCallbackStatic(nghttp2_session* /* session */,
                                         const nghttp2_frame* frame,
                                         void* userData)
    {
        BMCWEB_LOG_DEBUG("on_frame_recv_callback.  Frame type {}",
                         static_cast<int>(frame->hd.type));
        if (userData == nullptr)
        {
            BMCWEB_LOG_CRITICAL("user data was null?");
            return NGHTTP2_ERR_CALLBACK_FAILURE;
        }
        if (frame == nullptr)
        {
            BMCWEB_LOG_CRITICAL("frame was null?");
            return NGHTTP2_ERR_CALLBACK_FAILURE;
        }
        return userPtrToSelf(userData).onFrameRecvCallback(*frame);
    }

    static self_type& userPtrToSelf(void* userData)
    {
        // This method exists to keep the unsafe reinterpret cast in one
        // place.
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
        return *reinterpret_cast<self_type*>(userData);
    }

    static int onStreamCloseCallbackStatic(nghttp2_session* /* session */,
                                           int32_t streamId,
                                           uint32_t /*unused*/, void* userData)
    {
        BMCWEB_LOG_DEBUG("on_stream_close_callback stream {}", streamId);
        if (userData == nullptr)
        {
            BMCWEB_LOG_CRITICAL("user data was null?");
            return NGHTTP2_ERR_CALLBACK_FAILURE;
        }
        auto& self = userPtrToSelf(userData);
        auto it = self.streams.find(streamId);
        if (it == self.streams.end())
        {
            BMCWEB_LOG_ERROR("onStreamCloseCallback: stream {} not found",
                             streamId);
            return -1;
        }
        // NVIDIA code start
        // Cancel before erase to prevent resumeData() on a recycled stream id.
        if (it->second.watchSd)
        {
            it->second.watchSd->cancel();
            it->second.watchSd.reset();
        }
        if (it->second.streamAbortTimer)
        {
            it->second.streamAbortTimer->cancel();
            it->second.streamAbortTimer.reset();
        }
        // NVIDIA code end
        self.streams.erase(it);
        // streams map always has stream 0 (control); if only that remains,
        // the connection is idle -- switch to the longer keepalive timeout
        self.refreshDeadline();
        return 0;
    }

    int onHeaderCallback(const nghttp2_frame& frame,
                         std::span<const uint8_t> name,
                         std::span<const uint8_t> value)
    {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
        std::string_view nameSv(reinterpret_cast<const char*>(name.data()),
                                name.size());
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
        std::string_view valueSv(reinterpret_cast<const char*>(value.data()),
                                 value.size());

        BMCWEB_LOG_DEBUG("on_header_callback name: {} value {}", nameSv,
                         valueSv);
        if (frame.hd.type != NGHTTP2_HEADERS)
        {
            return 0;
        }
        if (frame.headers.cat != NGHTTP2_HCAT_REQUEST)
        {
            return 0;
        }
        auto thisStream = streams.find(frame.hd.stream_id);
        if (thisStream == streams.end())
        {
            BMCWEB_LOG_ERROR("Unknown stream{}", frame.hd.stream_id);
            close();
            return -1;
        }

        Request& thisReq = *thisStream->second.req;

        if (nameSv == ":path")
        {
            if (!thisReq.target(valueSv))
            {
                BMCWEB_LOG_WARNING("Rejecting request with invalid path");
                thisStream->second.valid = false;
            }
        }
        else if (nameSv == ":method")
        {
            boost::beast::http::verb verb =
                boost::beast::http::string_to_verb(valueSv);
            if (verb == boost::beast::http::verb::unknown)
            {
                BMCWEB_LOG_ERROR("Unknown http verb {}", valueSv);
                verb = boost::beast::http::verb::trace;
            }
            thisReq.method(verb);
        }
        else if (nameSv.starts_with(":"))
        {
            // Ignore all other http2 headers
            // :scheme and :authority are other valid http2 fields that might
            // show up here.
        }
        else
        {
            thisReq.addHeader(nameSv, valueSv);
            if (nameSv == "content-length")
            {
                uint64_t contentLength = 0;
                auto [ptr, err] = std::from_chars(valueSv.begin(),
                                                  valueSv.end(), contentLength);
                if (err != std::errc() || ptr != valueSv.end())
                {
                    BMCWEB_LOG_ERROR("Invalid content length {}", valueSv);
                    return NGHTTP2_ERR_TEMPORAL_CALLBACK_FAILURE;
                }
                thisStream->second.contentLength = contentLength;
            }
        }
        return 0;
    }

    static int onHeaderCallbackStatic(
        nghttp2_session* /* session */, const nghttp2_frame* frame,
        const uint8_t* name, size_t namelen, const uint8_t* value,
        size_t vallen, uint8_t /* flags */, void* userData)
    {
        if (userData == nullptr)
        {
            BMCWEB_LOG_CRITICAL("user data was null?");
            return NGHTTP2_ERR_CALLBACK_FAILURE;
        }
        if (frame == nullptr)
        {
            BMCWEB_LOG_CRITICAL("frame was null?");
            return NGHTTP2_ERR_CALLBACK_FAILURE;
        }
        if (name == nullptr)
        {
            BMCWEB_LOG_CRITICAL("name was null?");
            return NGHTTP2_ERR_CALLBACK_FAILURE;
        }
        if (value == nullptr)
        {
            BMCWEB_LOG_CRITICAL("value was null?");
            return NGHTTP2_ERR_CALLBACK_FAILURE;
        }
        return userPtrToSelf(userData).onHeaderCallback(*frame, {name, namelen},
                                                        {value, vallen});
    }

    int onBeginHeadersCallback(const nghttp2_frame& frame)
    {
        if (frame.hd.type == NGHTTP2_HEADERS &&
            frame.headers.cat == NGHTTP2_HCAT_REQUEST)
        {
            BMCWEB_LOG_DEBUG("create stream for id {}", frame.hd.stream_id);

            streams[frame.hd.stream_id];
            if (ngSession.setLocalWindowSize(
                    NGHTTP2_FLAG_NONE, frame.hd.stream_id, 16384 * 32) != 0)
            {
                BMCWEB_LOG_ERROR("Failed to set local window size");
            }
            refreshDeadline();
        }
        return 0;
    }

    static int onBeginHeadersCallbackStatic(nghttp2_session* /* session */,
                                            const nghttp2_frame* frame,
                                            void* userData)
    {
        BMCWEB_LOG_DEBUG("on_begin_headers_callback");
        if (userData == nullptr)
        {
            BMCWEB_LOG_CRITICAL("user data was null?");
            return NGHTTP2_ERR_CALLBACK_FAILURE;
        }
        if (frame == nullptr)
        {
            BMCWEB_LOG_CRITICAL("frame was null?");
            return NGHTTP2_ERR_CALLBACK_FAILURE;
        }
        return userPtrToSelf(userData).onBeginHeadersCallback(*frame);
    }

    void onStreamAbortTimer(int32_t streamId,
                            const boost::system::error_code& ec)
    {
        if (ec == boost::asio::error::operation_aborted)
        {
            return;
        }
        BMCWEB_LOG_WARNING(
            "HTTP/2 stream {} streamAbortTimer fired; RST_STREAM", streamId);
        ngSession.submitRstStream(streamId, NGHTTP2_CANCEL);
        writeBuffer();
    }

    static void afterWriteBuffer(const std::shared_ptr<self_type>& self,
                                 const boost::system::error_code& ec,
                                 size_t sendLength)
    {
        self->isWriting = false;
        BMCWEB_LOG_DEBUG("Sent {}", sendLength);
        if (ec)
        {
            self->close();
            return;
        }
        self->refreshDeadline();
        self->writeBuffer();
    }

    void writeBuffer()
    {
        if (closed || isWriting)
        {
            return;
        }
        std::span<const uint8_t> data = ngSession.memSend();
        if (data.empty())
        {
            return;
        }
        isWriting = true;
        if (httpType == HttpType::HTTPS)
        {
            boost::asio::async_write(
                adaptor, boost::asio::const_buffer(data.data(), data.size()),
                std::bind_front(afterWriteBuffer, shared_from_this()));
        }
        else if (httpType == HttpType::HTTP)
        {
            boost::asio::async_write(
                adaptor.next_layer(),
                boost::asio::const_buffer(data.data(), data.size()),
                std::bind_front(afterWriteBuffer, shared_from_this()));
        }
    }

    void close()
    {
        if (std::exchange(closed, true))
        {
            return;
        }
        cancelDeadlineTimer();
        adaptor.next_layer().close();
    }

    void afterDoRead(const std::shared_ptr<self_type>& /*self*/,
                     const boost::system::error_code& ec,
                     size_t bytesTransferred)
    {
        BMCWEB_LOG_DEBUG("{} async_read_some {} Bytes", logPtr(this),
                         bytesTransferred);

        if (ec)
        {
            // EOF is normal when client closes HTTP/2 connection
            // Only log non-EOF errors
            if (ec != boost::asio::error::eof &&
                ec != boost::asio::ssl::error::stream_truncated)
            {
                BMCWEB_LOG_ERROR("{} Error while reading: {}", logPtr(this),
                                 ec.message());
            }
            close();
            BMCWEB_LOG_DEBUG("{} from read(1)", logPtr(this));
            return;
        }
        // A read queued before close can still complete with buffered data.
        // The connection is terminal; do not dispatch frames or schedule I/O.
        if (closed)
        {
            return;
        }
        std::span<uint8_t> bufferSpan{inBuffer.data(), bytesTransferred};

        ssize_t readLen = ngSession.memRecv(bufferSpan);
        if (readLen < 0)
        {
            BMCWEB_LOG_ERROR("nghttp2_session_mem_recv returned {}", readLen);
            close();
            return;
        }
        refreshDeadline();
        writeBuffer();

        doRead();
    }

    void cancelDeadlineTimer()
    {
        timer.cancel();
        timerStarted = false;
        activeDeadlineType.reset();
        // Bump the generation so a completion for the just-canceled wait
        // (delivered asynchronously, possibly after a new timer has already
        // been armed) is recognized as stale in afterTimerWait().
        ++timerGeneration;
    }

    bool isMultipartActive() const
    {
        for (const auto& [id, stream] : streams)
        {
            if (stream.multipartActive)
            {
                return true;
            }
        }
        return false;
    }

    // Push the deadline back on read/write progress, so a long-running
    // transfer over an open stream isn't killed by the Default timeout
    // just because no new stream has opened or closed recently.
    void refreshDeadline()
    {
        if (closed)
        {
            return;
        }
        // If a multipart upload is in progress and the Multipart timer is
        // already running, let it run to its absolute 1-hour deadline rather
        // than sliding it forward on each received chunk (mirrors HTTP/1
        // behaviour). The armed type must be checked too: multipart is only
        // detected once handleHeaders() completes, which can be after a
        // shorter Keepalive/Default timer was armed for this connection.
        // Skipping the refresh then would leave that shorter deadline in
        // place and kill a valid long upload.
        if (timerStarted && isMultipartActive() &&
            activeDeadlineType == DeadlineTimerType::Multipart)
        {
            return;
        }

        cancelDeadlineTimer();
        // streams map always has stream 0 (control); if only that remains,
        // the connection is idle -- use the longer keepalive timeout
        if (streams.size() <= 1)
        {
            startDeadline(DeadlineTimerType::Keepalive);
            return;
        }
        if (isMultipartActive())
        {
            startDeadline(DeadlineTimerType::Multipart);
            return;
        }
        startDeadline(DeadlineTimerType::Default);
    }

    void afterTimerWait(const boost::system::error_code& ec,
                        uint64_t generation)
    {
        if (generation != timerGeneration)
        {
            // Stale callback for a timer arm that has since been canceled
            // and replaced; ignore it so it can't clobber the state of the
            // active timer.
            BMCWEB_LOG_DEBUG("{} HTTP2 stale timer callback ignored",
                             logPtr(this));
            return;
        }

        timerStarted = false;

        if (ec)
        {
            if (ec == boost::asio::error::operation_aborted)
            {
                BMCWEB_LOG_DEBUG("{} HTTP2 timer canceled", logPtr(this));
                return;
            }
            BMCWEB_LOG_CRITICAL("{} HTTP2 timer failed {}", logPtr(this), ec);
        }

        BMCWEB_LOG_WARNING("{} HTTP2 connection timed out, closing",
                           logPtr(this));
        close();
    }

    void startDeadline(DeadlineTimerType timerType)
    {
        if (closed || timerStarted)
        {
            return;
        }

        int timeoutDurationSeconds = BMCWEB_HTTP_RESPONSE_TIMEOUT;
        if (timerType == DeadlineTimerType::Keepalive)
        {
            timeoutDurationSeconds = 15 * 60;
        }
        else if (timerType == DeadlineTimerType::Multipart)
        {
            timeoutDurationSeconds = 60 * 60;
        }

        std::chrono::seconds timeout(timeoutDurationSeconds);

        uint64_t generation = ++timerGeneration;
        timer.expires_after(timeout);
        timer.async_wait([weakSelf = weak_from_this(),
                          generation](const boost::system::error_code& ec) {
            std::shared_ptr<self_type> self = weakSelf.lock();
            if (!self)
            {
                return;
            }
            self->afterTimerWait(ec, generation);
        });
        timerStarted = true;
        activeDeadlineType = timerType;
        BMCWEB_LOG_DEBUG("{} HTTP2 timer started ({} seconds)", logPtr(this),
                         timeoutDurationSeconds);
    }

    void doRead()
    {
        if (closed)
        {
            return;
        }
        BMCWEB_LOG_DEBUG("{} doRead", logPtr(this));
        if (httpType == HttpType::HTTPS)
        {
            adaptor.async_read_some(boost::asio::buffer(inBuffer),
                                    std::bind_front(&self_type::afterDoRead,
                                                    this, shared_from_this()));
        }
        else if (httpType == HttpType::HTTP)
        {
            adaptor.next_layer().async_read_some(
                boost::asio::buffer(inBuffer),
                std::bind_front(&self_type::afterDoRead, this,
                                shared_from_this()));
        }
    }

    void readClientIp()
    {
        utility::getClientIpAddress(adaptor, ip);
    }

    // A mapping from http2 stream ID to Stream Data
    std::map<int32_t, Http2StreamData> streams;
    // Add the 9 octets for the frame header so we can unpack one full
    // data frame at a time
    std::array<uint8_t, frameSize + 9> inBuffer{};

    HttpType httpType = HttpType::BOTH;
    boost::asio::ssl::stream<Adaptor> adaptor;
    bool isWriting = false;
    // Terminal lifecycle state. Async completions may still arrive after close.
    bool closed = false;

    nghttp2_session ngSession;

    Handler* handler;

    boost::asio::ip::address ip;

    std::function<std::string()>& getCachedDateStr;

    // Releases the mTLS session when this connection is destroyed. The
    // session is read through the guard, as registration may swap it.
    std::shared_ptr<persistent_data::MtlsSessionGuard> mtlsGuard;

    boost::asio::steady_timer timer;
    bool timerStarted = false;
    std::optional<DeadlineTimerType> activeDeadlineType;
    uint64_t timerGeneration = 0;

    using std::enable_shared_from_this<
        HTTP2Connection<Adaptor, Handler>>::shared_from_this;

    using std::enable_shared_from_this<
        HTTP2Connection<Adaptor, Handler>>::weak_from_this;
};
} // namespace crow
