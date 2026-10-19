// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES.
// All rights reserved.

#include "bmcweb_config.h"

#include "async_resp.hpp"
#include "dbus_singleton.hpp"
#include "dbus_utility.hpp"
#include "error_messages.hpp"
#include "http/http_body.hpp"
#include "http/http_client.hpp"
#include "http/http_request.hpp"
#include "http_response.hpp"
#include "io_context_singleton.hpp"
#include "multipart_parser.hpp"
#include "nvidia_multipart_update.hpp"
#include "nvidia_update_service.hpp"
#include "ssl_key_handler.hpp"
#include "task.hpp"
#include "update_service.hpp"

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/types.h>
#include <systemd/sd-bus.h>
#include <unistd.h>

#include <boost/asio/buffer.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/local/stream_protocol.hpp>
#include <boost/asio/posix/descriptor_base.hpp>
#include <boost/asio/posix/stream_descriptor.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/read_until.hpp>
#include <boost/asio/write.hpp>
#include <boost/beast/core/error.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/http/field.hpp>
#include <boost/beast/http/message_fwd.hpp>
#include <boost/beast/http/read.hpp>
#include <boost/beast/http/status.hpp>
#include <boost/beast/http/string_body_fwd.hpp>
#include <boost/beast/http/verb.hpp>
#include <boost/system/errc.hpp>
#include <boost/url/url.hpp>
#include <nlohmann/json.hpp>
#include <sdbusplus/asio/connection.hpp>
#include <sdbusplus/message.hpp>
#include <sdbusplus/message/native_types.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

#include "gtest/gtest.h"

// Nvidia code starts here

namespace redfish::nvidia
{
namespace
{

// First message of an error response, as rendered to the client.
nlohmann::json& errorMessage(crow::Response& res)
{
    return res.jsonValue["error"]["@Message.ExtendedInfo"][0];
}

std::shared_ptr<UpdateCtx> makeCtx()
{
    std::error_code ec;
    crow::Request req("", ec);
    task::Payload payload(req);
    std::shared_ptr<UpdateCtx> ctx =
        std::make_shared<UpdateCtx>(0, std::move(payload));
    // handleUpdateServiceMultipartUpdatePostHeaders() assigns this straight
    // after construction, so no UpdateCtx reaches a callback without it.
    // Tests that report an error would otherwise dereference a null pointer.
    ctx->asyncResp = std::make_shared<bmcweb::AsyncResp>();
    return ctx;
}

std::shared_ptr<PLDMUpdateCtx> makePLDMCtx(bool preUpdateValidation)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    std::error_code ec;
    crow::Request req("", ec);
    task::Payload payload(req);
    boost::asio::local::stream_protocol::socket socket(getIoContext());
    return std::make_shared<PLDMUpdateCtx>(
        asyncResp, std::move(payload), std::move(socket), "OnReset", false,
        std::vector<sdbusplus::object_path>{}, FirmwarePackageInfo{},
        preUpdateValidation, []() {}, []() {});
}

TEST(PLDMUpdateCtx, PreservesPreUpdateValidationTrue)
{
    EXPECT_TRUE(makePLDMCtx(true)->preUpdateValidation);
}

TEST(PLDMUpdateCtx, PreservesPreUpdateValidationFalse)
{
    EXPECT_FALSE(makePLDMCtx(false)->preUpdateValidation);
}

TEST(PLDMUpdateCtx, RejectsImageDataOverLimit)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    std::error_code ec;
    crow::Request req("", ec);
    task::Payload payload(req);
    boost::asio::local::stream_protocol::socket socket(getIoContext());
    bool failed = false;
    auto ctx = std::make_shared<PLDMUpdateCtx>(
        asyncResp, std::move(payload), std::move(socket), "OnReset", false,
        std::vector<sdbusplus::object_path>{},
        FirmwarePackageInfo{"nvfw_release.fwpkg",
                            redfish::firmwareImageLimitBytes + 1U},
        false, []() {}, [&failed]() { failed = true; });
    ctx->bytesWritten = redfish::firmwareImageLimitBytes;

    ctx->gotBytes({}, 1U);

    EXPECT_TRUE(failed);
    EXPECT_EQ(ctx->bytesWritten, redfish::firmwareImageLimitBytes);
    EXPECT_EQ(asyncResp->res.resultInt(), 413);
    EXPECT_EQ(asyncResp->res
                  .jsonValue["error"]["@Message.ExtendedInfo"][0]["MessageId"],
              "NvidiaUpdate.1.4.FirmwarePackageSizeExceeded");
    EXPECT_EQ(asyncResp->res.jsonValue["error"]["@Message.ExtendedInfo"][0]
                                      ["MessageArgs"][0],
              "nvfw_release.fwpkg");
}

TEST(PLDMUpdateCtx, WritesStreamedBytesToStagingFd)
{
    // Both backings: a memfd, as on platforms without the staging
    // directory, and an anonymous file in one.
    const std::string stagingDir =
        std::filesystem::temp_directory_path().string();
    for (const bool fileBacked : {false, true})
    {
        boost::asio::io_context ioc;
        auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
        std::error_code ec;
        crow::Request req("", ec);
        task::Payload payload(req);
        boost::asio::local::stream_protocol::socket socket(ioc);
        bool failed = false;
        auto staged = std::make_shared<MemoryFileDescriptor>(
            fileBacked ? openFirmwareStagingFdIn(stagingDir, "fw")
                       : FirmwareStagingFd{memfd_create("fw", 0), false});
        ASSERT_GE(staged->fd, 0);
        ASSERT_EQ(staged->fileBacked, fileBacked);
        auto ctx = std::make_shared<PLDMUpdateCtx>(
            asyncResp, std::move(payload), std::move(socket), "OnReset", false,
            std::vector<sdbusplus::object_path>{}, FirmwarePackageInfo{}, false,
            []() {}, [&failed]() { failed = true; }, staged);
        EXPECT_EQ(ctx->memfd.fileBacked, fileBacked);
        constexpr std::string_view chunk = "fwpkg";
        std::ranges::copy(chunk, ctx->buffer.begin());

        ctx->gotBytes({}, chunk.size());

        EXPECT_FALSE(failed);
        EXPECT_EQ(asyncResp->res.resultInt(), 200);
        EXPECT_EQ(ctx->bytesWritten, chunk.size());
        EXPECT_EQ(ctx->stagedSize(), chunk.size());
    }
}

TEST(PLDMUpdateCtx, FailedStagingWriteReportsStagingError)
{
    for (const bool fileBacked : {false, true})
    {
        auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
        std::error_code ec;
        crow::Request req("", ec);
        task::Payload payload(req);
        boost::asio::local::stream_protocol::socket socket(getIoContext());
        bool failed = false;
        auto ctx = std::make_shared<PLDMUpdateCtx>(
            asyncResp, std::move(payload), std::move(socket), "OnReset", false,
            std::vector<sdbusplus::object_path>{},
            FirmwarePackageInfo{"nvfw_release.fwpkg", 1U}, false, []() {},
            [&failed]() { failed = true; });
        // A read-only descriptor makes the staging write fail.
        ASSERT_EQ(close(ctx->memfd.fd), 0);
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg)
        ctx->memfd.fd = open("/dev/null", O_RDONLY | O_CLOEXEC);
        ASSERT_GE(ctx->memfd.fd, 0);
        ctx->memfd.fileBacked = fileBacked;

        ctx->gotBytes({}, 1U);

        EXPECT_TRUE(failed);
        // Counted just before the write, so the write itself failed.
        EXPECT_EQ(ctx->bytesWritten, 1U);
        EXPECT_EQ(asyncResp->res.resultInt(), 507);
        EXPECT_EQ(errorMessage(asyncResp->res)["MessageId"],
                  "NvidiaUpdate.1.4.FirmwarePackageStagingError");
        EXPECT_EQ(errorMessage(asyncResp->res)["MessageArgs"][0],
                  "nvfw_release.fwpkg");
    }
}

TEST(PLDMUpdateCtx, FailedStagingFlushStopsDispatch)
{
    for (const bool fileBacked : {false, true})
    {
        auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
        std::error_code ec;
        crow::Request req("", ec);
        task::Payload payload(req);
        boost::asio::local::stream_protocol::socket socket(getIoContext());
        bool failed = false;
        auto ctx = std::make_shared<PLDMUpdateCtx>(
            asyncResp, std::move(payload), std::move(socket), "OnReset", false,
            std::vector<sdbusplus::object_path>{}, FirmwarePackageInfo{}, false,
            []() {}, [&failed]() { failed = true; });
        // fdatasync() fails on a character device.  Only a staging file is
        // flushed, so a memfd goes on to the in-progress gate.
        ASSERT_EQ(close(ctx->memfd.fd), 0);
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg)
        ctx->memfd.fd = open("/dev/null", O_RDONLY | O_CLOEXEC);
        ASSERT_GE(ctx->memfd.fd, 0);
        ctx->memfd.fileBacked = fileBacked;
        redfish::fwUpdateInProgress = true;

        ctx->doUpdate();
        redfish::fwUpdateInProgress = false;

        EXPECT_TRUE(failed);
        if (fileBacked)
        {
            EXPECT_EQ(asyncResp->res.resultInt(), 507);
            EXPECT_EQ(errorMessage(asyncResp->res)["MessageId"],
                      "NvidiaUpdate.1.4.FirmwarePackageStagingError");
        }
        else
        {
            EXPECT_EQ(asyncResp->res.resultInt(), 409);
            EXPECT_EQ(errorMessage(asyncResp->res)["MessageId"],
                      "NvidiaUpdate.1.4.FirmwareUpdateInProgress");
        }
    }
}

std::string expectedSetHeadersOutput(const std::string& boundary,
                                     const std::string& paramsJson,
                                     const std::string& fileName = "UpdateFile")
{
    return "--" + boundary +
           "\r\nContent-Disposition: form-data; name=\"UpdateParameters\"\r\n"
           "Content-Type: application/json\r\n"
           "\r\n" +
           paramsJson + "\r\n--" + boundary +
           "\r\nContent-Disposition: form-data; name=\"UpdateFile\"; filename=\"" +
           fileName +
           "\"\r\n"
           "Content-Type: application/octet-stream\r\n"
           "\r\n";
}

void checkParseFailureAbortsHttp(bool parseFirst, bool repeatFailure = false)
{
    auto& ioc = getIoContext();
    ioc.restart();
    boost::asio::ip::tcp::acceptor listener(ioc,
                                            {boost::asio::ip::tcp::v4(), 0});
    boost::urls::url host(
        "http://127.0.0.1:" + std::to_string(listener.local_endpoint().port()));
    auto policy = std::make_shared<crow::ConnectionPolicy>();
    policy->maxRetryAttempts = 0;
    auto ctx = makeCtx();
    ctx->asyncResp = std::make_shared<bmcweb::AsyncResp>();
    size_t completions = 0;
    ctx->asyncResp->res.setCompleteRequestHandler(
        [ctx, &completions](crow::Response& response) {
            EXPECT_EQ(response.resultInt(), 400);
            EXPECT_FALSE(ctx->satelliteClient);
            ++completions;
        });
    ctx->satelliteClient = std::make_shared<crow::ConnectionInfo>(
        ioc, "NvidiaMultipartUpdateTest", policy, host,
        ensuressl::VerifyCertificate::NoVerify, 0);
    auto client = ctx->satelliteClient;
    int httpResponses = 0;
    int retirements = 0;
    client->req.method(boost::beast::http::verb::get);
    client->req.target("/");
    client->callback = [&httpResponses](bool, uint32_t, crow::Response&) {
        ++httpResponses;
    };
    client->onComplete = [ctx, &retirements] {
        ++retirements;
        ctx->onHttpClientComplete(ctx);
    };
    client->startRequest();
    ASSERT_EQ(ioc.run_one(), 1U);
    ctx->state = UpdateCtx::State::WAITING_FOR_UPDATE_FILE_DATA;
    ctx->onParseError(ctx, ParserError::ERROR_BOUNDARY_FORMAT);
    ASSERT_TRUE(ctx->asyncResp);
    const auto localError = ctx->asyncResp->res.jsonValue;
    if (repeatFailure)
    {
        ctx->failClientResponse();
        ctx->failClientResponse();
        EXPECT_EQ(ctx->asyncResp->res.resultInt(), 400);
        EXPECT_EQ(ctx->asyncResp->res.jsonValue, localError);
        EXPECT_EQ(retirements, 0);
        EXPECT_EQ(completions, 0U);
    }
    crow::Response late;
    late.result(boost::beast::http::status::ok);
    ctx->onHttpClientDataSendComplete(
        ctx, std::string(BMCWEB_REDFISH_AGGREGATION_PREFIX), host, false, 0,
        late);
    EXPECT_EQ(ctx->asyncResp->res.resultInt(), 400);
    EXPECT_EQ(ctx->asyncResp->res.jsonValue, localError);
    if (parseFirst)
    {
        ctx->onParseComplete(ctx);
    }
    EXPECT_TRUE(ctx->asyncResp);
    EXPECT_EQ(retirements, 0);
    EXPECT_EQ(completions, 0U);

    ioc.run_for(std::chrono::seconds(1));
    EXPECT_TRUE(ioc.stopped());
    EXPECT_TRUE(client->available());
    EXPECT_FALSE(ctx->satelliteClient);
    EXPECT_EQ(httpResponses, 0);
    EXPECT_EQ(retirements, 1);
    if (!parseFirst)
    {
        ASSERT_TRUE(ctx->asyncResp);
        EXPECT_EQ(ctx->asyncResp->res.resultInt(), 400);
        EXPECT_EQ(completions, 0U);
        ctx->onParseComplete(ctx);
    }
    EXPECT_FALSE(ctx->asyncResp);
    EXPECT_EQ(completions, 1U);
    // A late result must also be harmless after the response is released.
    ctx->onHttpClientDataSendComplete(
        ctx, std::string(BMCWEB_REDFISH_AGGREGATION_PREFIX), host, false, 0,
        late);
    EXPECT_EQ(completions, 1U);
    if (repeatFailure)
    {
        ctx->failClientResponse();
        client->abort();
        ioc.restart();
        EXPECT_EQ(ioc.poll(), 0U);
        EXPECT_EQ(retirements, 1);
        EXPECT_EQ(completions, 1U);
        EXPECT_EQ(httpResponses, 0);
    }
}

TEST(OnParseError, AbortsHttpBeforeReleasingDrainedResponse)
{
    checkParseFailureAbortsHttp(true);
}

TEST(OnParseError, AbortsHttpBeforeInboundDrain)
{
    checkParseFailureAbortsHttp(false);
}

TEST(FailClientResponse, RepeatedFailureAbortsHttpOnce)
{
    checkParseFailureAbortsHttp(true, true);
}

TEST(ReleaseClientResponseIfReady, NormalResponseDoesNotWaitForHttpRelay)
{
    auto ctx = makeCtx();
    ctx->asyncResp = std::make_shared<bmcweb::AsyncResp>();
    int completions = 0;
    ctx->asyncResp->res.setCompleteRequestHandler(
        [&completions](crow::Response&) { ++completions; });
    ctx->state = UpdateCtx::State::WAITING_FOR_UPDATE_FILE_DATA;
    auto policy = std::make_shared<crow::ConnectionPolicy>();
    ctx->satelliteClient = std::make_shared<crow::ConnectionInfo>(
        getIoContext(), "NvidiaMultipartUpdateTest", policy,
        boost::urls::url("http://127.0.0.1/"),
        ensuressl::VerifyCertificate::NoVerify, 0);
    ctx->responseReady = true;
    ctx->parseComplete = true;
    ctx->releaseClientResponseIfReady();
    EXPECT_FALSE(ctx->asyncResp);
    EXPECT_TRUE(ctx->satelliteClient);
    EXPECT_EQ(completions, 1);
    ctx->onHttpClientComplete(ctx);
    EXPECT_FALSE(ctx->satelliteClient);
    EXPECT_EQ(completions, 1);
}

TEST(OnParseError, AbortsDuringHttpHeaderHandoff)
{
    auto& ioc = getIoContext();
    ioc.restart();
    boost::asio::ip::tcp::acceptor listener(ioc,
                                            {boost::asio::ip::tcp::v4(), 0});
    boost::urls::url host(
        "http://127.0.0.1:" + std::to_string(listener.local_endpoint().port()));
    auto peer = std::make_shared<boost::asio::ip::tcp::socket>(ioc);
    auto buffer = std::make_shared<boost::beast::flat_buffer>();
    auto request = std::make_shared<
        boost::beast::http::request<boost::beast::http::string_body>>();
    auto header = std::make_shared<std::string>(
        "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\n"
        "Content-Length: 4096\r\n\r\n");
    listener.async_accept(*peer, [&listener, peer, buffer, request,
                                  header](boost::system::error_code ec) {
        ASSERT_FALSE(ec) << ec.message();
        listener.close();
        boost::beast::http::async_read(
            *peer, *buffer, *request,
            [peer, buffer, request,
             header](boost::system::error_code readEc, size_t) {
                ASSERT_FALSE(readEc) << readEc.message();
                boost::asio::async_write(
                    *peer, boost::asio::buffer(*header),
                    [peer, header](boost::system::error_code writeEc, size_t) {
                        EXPECT_FALSE(writeEc) << writeEc.message();
                    });
            });
    });
    auto policy = std::make_shared<crow::ConnectionPolicy>();
    policy->maxRetryAttempts = 0;
    auto ctx = makeCtx();
    ctx->asyncResp = std::make_shared<bmcweb::AsyncResp>();
    int completions = 0;
    int headers = 0;
    bool inHeaders = false;
    ctx->asyncResp->res.setCompleteRequestHandler(
        [ctx, &inHeaders, &completions](crow::Response& response) {
            EXPECT_FALSE(inHeaders);
            EXPECT_EQ(response.resultInt(), 400);
            EXPECT_FALSE(ctx->satelliteClient);
            ++completions;
        });
    ctx->satelliteClient = std::make_shared<crow::ConnectionInfo>(
        ioc, "NvidiaMultipartUpdateTest", policy, host,
        ensuressl::VerifyCertificate::NoVerify, 0);
    auto client = ctx->satelliteClient;
    client->req.method(boost::beast::http::verb::get);
    client->req.target("/");
    client->callback = [ctx, &headers, &inHeaders, &completions](
                           bool, uint32_t, crow::Response& response) {
        ++headers;
        ASSERT_TRUE(response.response.body().file().is_open());
        inHeaders = true;
        ctx->state = UpdateCtx::State::WAITING_FOR_UPDATE_FILE_DATA;
        ctx->onParseError(ctx, ParserError::ERROR_BOUNDARY_FORMAT);
        ctx->onParseComplete(ctx);
        EXPECT_TRUE(ctx->asyncResp);
        EXPECT_EQ(completions, 0);
        inHeaders = false;
    };
    client->onComplete = [ctx] { ctx->onHttpClientComplete(ctx); };
    client->startRequest();
    ioc.run_for(std::chrono::seconds(1));
    EXPECT_TRUE(ioc.stopped());
    EXPECT_EQ(headers, 1);
    EXPECT_EQ(completions, 1);
    EXPECT_TRUE(client->available());
    EXPECT_FALSE(ctx->asyncResp);
}

TEST(OnParseError, AbortsHttpRetryBackoffWithoutAnotherConnection)
{
    boost::asio::io_context ioc;
    boost::asio::ip::tcp::acceptor listener(ioc,
                                            {boost::asio::ip::tcp::v4(), 0});
    boost::urls::url host(
        "http://127.0.0.1:" + std::to_string(listener.local_endpoint().port()));
    auto response = std::make_shared<std::string>(
        "HTTP/1.1 503 Service Unavailable\r\nContent-Type: application/json\r\n"
        "Content-Length: 2\r\nConnection: close\r\n\r\n{}");
    int connections = 0;
    std::function<void()> acceptNext;
    acceptNext = [&ioc, &listener, &connections, &acceptNext, response] {
        auto peer = std::make_shared<boost::asio::ip::tcp::socket>(ioc);
        listener.async_accept(*peer, [&connections, &acceptNext, peer,
                                      response](boost::system::error_code ec) {
            if (ec)
            {
                EXPECT_EQ(ec, boost::asio::error::operation_aborted);
                return;
            }
            ++connections;
            acceptNext();
            auto buffer = std::make_shared<boost::beast::flat_buffer>();
            auto request = std::make_shared<
                boost::beast::http::request<boost::beast::http::string_body>>();
            boost::beast::http::async_read(
                *peer, *buffer, *request,
                [peer, buffer, request,
                 response](boost::system::error_code readEc, size_t) {
                    EXPECT_FALSE(readEc) << readEc.message();
                    if (readEc)
                    {
                        return;
                    }
                    boost::asio::async_write(
                        *peer, boost::asio::buffer(*response),
                        [peer,
                         response](boost::system::error_code writeEc, size_t) {
                            EXPECT_FALSE(writeEc) << writeEc.message();
                            boost::system::error_code ignored;
                            peer->close(ignored);
                        });
                });
        });
    };
    acceptNext();

    auto policy = std::make_shared<crow::ConnectionPolicy>();
    policy->maxRetryAttempts = 1;
    policy->retryIntervalSecs = std::chrono::hours(1);
    auto ctx = makeCtx();
    ctx->state = UpdateCtx::State::WAITING_FOR_UPDATE_FILE_DATA;
    ctx->asyncResp = std::make_shared<bmcweb::AsyncResp>();
    int completions = 0;
    int retirements = 0;
    int httpResponses = 0;
    ctx->asyncResp->res.setCompleteRequestHandler(
        [ctx, &retirements, &completions](crow::Response& res) {
            EXPECT_EQ(res.resultInt(), 400);
            EXPECT_FALSE(ctx->satelliteClient);
            EXPECT_EQ(retirements, 1);
            ++completions;
        });
    ctx->satelliteClient = std::make_shared<crow::ConnectionInfo>(
        ioc, "NvidiaMultipartUpdateTest", policy, host,
        ensuressl::VerifyCertificate::NoVerify, 0);
    auto client = ctx->satelliteClient;
    client->req.method(boost::beast::http::verb::get);
    client->req.target("/");
    client->callback = [&httpResponses](bool, uint32_t, crow::Response&) {
        ++httpResponses;
    };
    client->onComplete = [ctx, &retirements, &listener] {
        ++retirements;
        ctx->onHttpClientComplete(ctx);
        listener.close();
    };
    int responseChecks = 0;
    bool abortedDuringBackoff = false;
    policy->invalidResp =
        [&ioc, &responseChecks, &client, &ctx, &connections, &retirements,
         &completions, &abortedDuringBackoff](unsigned int code) {
            EXPECT_EQ(code, 503U);
            if (++responseChecks == 2)
            {
                // Run after the failing read callback has armed the retry
                // timer.
                boost::asio::post(ioc, [client, ctx, &connections, &retirements,
                                        &completions, &abortedDuringBackoff] {
                    EXPECT_FALSE(client->available());
                    EXPECT_EQ(connections, 1);
                    EXPECT_EQ(retirements, 0);
                    ctx->onParseError(ctx, ParserError::ERROR_BOUNDARY_FORMAT);
                    ctx->onParseComplete(ctx);
                    EXPECT_TRUE(ctx->asyncResp);
                    EXPECT_EQ(retirements, 0);
                    EXPECT_EQ(completions, 0);
                    abortedDuringBackoff = true;
                });
            }
            return crow::defaultRetryHandler(code);
        };
    client->startRequest();
    ioc.run_for(std::chrono::seconds(1));
    EXPECT_TRUE(ioc.stopped());
    EXPECT_TRUE(abortedDuringBackoff);
    EXPECT_EQ(responseChecks, 2);
    EXPECT_EQ(connections, 1);
    EXPECT_EQ(httpResponses, 0);
    EXPECT_EQ(retirements, 1);
    EXPECT_EQ(completions, 1);
    EXPECT_TRUE(client->available());
    EXPECT_FALSE(ctx->satelliteClient);
    EXPECT_FALSE(ctx->asyncResp);
}

TEST(OnParseError, AbortsRealSatellitePostWithUnfinishedUpload)
{
    struct Observations
    {
        int results = 0;
        int retirements = 0;
        int completions = 0;
        bool abortedDuringUpload = false;
        nlohmann::json selectedError;
        std::string received;
    };
    auto observed = std::make_shared<Observations>();
    auto& ioc = getIoContext();
    ioc.restart();
    boost::asio::ip::tcp::acceptor listener(ioc,
                                            {boost::asio::ip::tcp::v4(), 0});
    auto peer = std::make_shared<boost::asio::ip::tcp::socket>(ioc);
    boost::urls::url host(
        "http://127.0.0.1:" + std::to_string(listener.local_endpoint().port()));
    auto ctx = makeCtx();
    ctx->state = UpdateCtx::State::WAITING_FOR_SAT_CONTROLLER_INFO_COMPLETE;
    ctx->pauseReadCb = [] {};
    ctx->resumeReadCb = [] {};
    const std::string preamble = expectedSetHeadersOutput(
        std::string(ctx->multipartSerializer.getBoundary()), "{}",
        ctx->package.name);
    const int uploadFd = ctx->fileGetSocket.native_handle();
    ctx->asyncResp->res.setCompleteRequestHandler(
        [observed,
         weakCtx = std::weak_ptr<UpdateCtx>(ctx)](crow::Response& res) {
            EXPECT_EQ(res.resultInt(), 400);
            EXPECT_EQ(res.jsonValue, observed->selectedError);
            EXPECT_EQ(observed->retirements, 1);
            if (auto owner = weakCtx.lock())
            {
                EXPECT_FALSE(owner->satelliteClient);
            }
            ++observed->completions;
        });
    std::unordered_map<std::string, boost::urls::url> satelliteInfo;
    satelliteInfo.emplace(BMCWEB_REDFISH_AGGREGATION_PREFIX, host);
    ctx->satControllerGetComplete(ctx, {}, 4096, boost::system::error_code{},
                                  satelliteInfo);
    auto client = ctx->satelliteClient;
    ASSERT_TRUE(client);
    EXPECT_EQ(client->req.method(), boost::beast::http::verb::post);
    EXPECT_EQ(ctx->state, UpdateCtx::State::WAITING_FOR_UPDATE_FILE_DATA);
    client->callback =
        [observed, result = std::move(client->callback)](
            bool keepAlive, uint32_t connId, crow::Response& res) {
            ++observed->results;
            result(keepAlive, connId, res);
        };
    client->onComplete = [ctx, observed,
                          acknowledge = std::move(client->onComplete)] {
        EXPECT_TRUE(ctx->asyncResp);
        if (ctx->asyncResp)
        {
            EXPECT_EQ(ctx->asyncResp->res.resultInt(), 400);
            EXPECT_EQ(ctx->asyncResp->res.jsonValue, observed->selectedError);
        }
        EXPECT_TRUE(ctx->satelliteClient);
        EXPECT_EQ(observed->completions, 0);
        ++observed->retirements;
        acknowledge();
    };
    listener.async_accept(*peer, [peer, observed, ctx, client, preamble,
                                  uploadFd](boost::system::error_code ec) {
        if (ec)
        {
            EXPECT_EQ(ec, boost::asio::error::operation_aborted);
            return;
        }
        boost::asio::async_read_until(
            *peer, boost::asio::dynamic_buffer(observed->received), preamble,
            [peer, observed, ctx, client,
             uploadFd](boost::system::error_code readEc, size_t bytes) {
                if (readEc)
                {
                    EXPECT_EQ(readEc, boost::asio::error::operation_aborted);
                    return;
                }
                EXPECT_EQ(
                    observed->received.find(
                        "POST /redfish/v1/UpdateService/update-multipart HTTP/1.1\r\n"),
                    0U);
                EXPECT_EQ(bytes, observed->received.size());
                // Probe only a duplicate; the request retains the upload fd.
                const int probeFd = dup(uploadFd);
                ASSERT_GE(probeFd, 0);
                boost::asio::posix::stream_descriptor probe(
                    peer->get_executor(), probeFd);
                boost::asio::posix::descriptor_base::bytes_readable available;
                boost::system::error_code probeEc;
                probe.io_control(available, probeEc);
                ASSERT_FALSE(probeEc) << probeEc.message();
                ASSERT_EQ(available.get(), 0U);
                // Close before aborting the relay, without any async
                // operations.
                probe.close(probeEc);
                ASSERT_FALSE(probeEc) << probeEc.message();
                ASSERT_TRUE(ctx->fileSendSocket.is_open());
                ASSERT_TRUE(client->req.body().file().is_open());
                ASSERT_FALSE(client->available());
                ASSERT_TRUE(ctx->asyncResp);
                EXPECT_EQ(observed->results, 0);
                EXPECT_EQ(observed->retirements, 0);
                ctx->onParseError(ctx, ParserError::ERROR_BOUNDARY_FORMAT);
                ASSERT_TRUE(ctx->asyncResp);
                EXPECT_EQ(ctx->asyncResp->res.resultInt(), 400);
                observed->selectedError = ctx->asyncResp->res.jsonValue;
                EXPECT_FALSE(observed->selectedError.empty());
                ctx->onParseComplete(ctx);
                EXPECT_TRUE(ctx->asyncResp);
                EXPECT_EQ(ctx->satelliteClient, client);
                EXPECT_FALSE(client->available());
                EXPECT_TRUE(client->req.body().file().is_open());
                EXPECT_EQ(observed->retirements, 0);
                EXPECT_EQ(observed->completions, 0);
                observed->abortedDuringUpload = true;
            });
    });
    ioc.run_for(std::chrono::seconds(1));
    EXPECT_TRUE(ioc.stopped());
    EXPECT_TRUE(observed->abortedDuringUpload);
    EXPECT_EQ(observed->results, 0);
    EXPECT_EQ(observed->retirements, 1);
    EXPECT_EQ(observed->completions, 1);
    EXPECT_TRUE(client->available());
    EXPECT_FALSE(ctx->satelliteClient);
    EXPECT_FALSE(ctx->asyncResp);

    // Cancel server operations even if an assertion prevented the parse error.
    boost::system::error_code ignored;
    listener.close(ignored);
    peer->close(ignored);
    client->abort();
    ctx->fileSendSocket.close(ignored);
    ioc.restart();
    ioc.run_for(std::chrono::seconds(1));
    EXPECT_TRUE(ioc.stopped());
    EXPECT_EQ(observed->results, 0);
    EXPECT_EQ(observed->retirements, 1);
    EXPECT_EQ(observed->completions, 1);
}

TEST(SetHeaders, EmptyTargetsNoParams)
{
    auto ctx = makeCtx();
    std::string boundary(ctx->multipartSerializer.getBoundary());

    ctx->setHeaders({});

    EXPECT_EQ(ctx->pendingWriteBuffer,
              expectedSetHeadersOutput(boundary, "{}"));
}

TEST(SetHeaders, WithTargets)
{
    auto ctx = makeCtx();
    std::string boundary(ctx->multipartSerializer.getBoundary());

    ctx->setHeaders({"target1", "target2"});

    EXPECT_EQ(ctx->pendingWriteBuffer,
              expectedSetHeadersOutput(boundary,
                                       R"({"Targets":["target1","target2"]})"));
}

TEST(SetHeaders, WithApplyTime)
{
    auto ctx = makeCtx();
    std::string boundary(ctx->multipartSerializer.getBoundary());
    ctx->multiRet.params.applyTime = "Immediate";

    ctx->setHeaders({});

    EXPECT_EQ(ctx->pendingWriteBuffer,
              expectedSetHeadersOutput(
                  boundary, R"({"@Redfish.OperationApplyTime":"Immediate"})"));
}

TEST(SetHeaders, WithForceUpdateTrue)
{
    auto ctx = makeCtx();
    std::string boundary(ctx->multipartSerializer.getBoundary());
    ctx->multiRet.params.forceUpdate = true;

    ctx->setHeaders({});

    EXPECT_EQ(ctx->pendingWriteBuffer,
              expectedSetHeadersOutput(boundary, R"({"ForceUpdate":true})"));
}

TEST(SetHeaders, WithPreUpdateValidationTrue)
{
    auto ctx = makeCtx();
    std::string boundary(ctx->multipartSerializer.getBoundary());
    ctx->multiRet.params.preUpdateValidation = true;

    ctx->setHeaders({});

    EXPECT_EQ(ctx->pendingWriteBuffer,
              expectedSetHeadersOutput(
                  boundary,
                  R"({"Oem":{"Nvidia":{"PreUpdateValidation":true}}})"));
}

TEST(SetHeaders, WithPreUpdateValidationFalse)
{
    auto ctx = makeCtx();
    std::string boundary(ctx->multipartSerializer.getBoundary());
    ctx->multiRet.params.preUpdateValidation = false;

    ctx->setHeaders({});

    EXPECT_EQ(ctx->pendingWriteBuffer,
              expectedSetHeadersOutput(
                  boundary,
                  R"({"Oem":{"Nvidia":{"PreUpdateValidation":false}}})"));
}

TEST(SetHeaders, AllParams)
{
    auto ctx = makeCtx();
    std::string boundary(ctx->multipartSerializer.getBoundary());
    ctx->multiRet.params.applyTime = "OnReset";
    ctx->multiRet.params.forceUpdate = false;

    ctx->setHeaders(
        {"http://bmc/redfish/v1/UpdateService/FirmwareInventory/fw0"});

    // nlohmann sorts keys by byte value: '@' (0x40) precedes 'F'/'T'.
    EXPECT_EQ(
        ctx->pendingWriteBuffer,
        expectedSetHeadersOutput(
            boundary,
            R"({"@Redfish.OperationApplyTime":"OnReset","ForceUpdate":false,"Targets":["http://bmc/redfish/v1/UpdateService/FirmwareInventory/fw0"]})"));
}

TEST(SetHeaders, ForwardsThePackageNameToTheSatellite)
{
    auto ctx = makeCtx();
    ctx->package.name = "nvfw_release.fwpkg";

    ctx->setHeaders({});

    // Without the filename the satellite has no way to name the package in
    // its own messages and falls back to the part name.
    EXPECT_EQ(ctx->pendingWriteBuffer,
              expectedSetHeadersOutput(
                  std::string(ctx->multipartSerializer.getBoundary()), "{}",
                  "nvfw_release.fwpkg"));
}

TEST(ParseFormPartFileName, StripsCharactersUnsafeInAQuotedString)
{
    auto ctx = makeCtx();
    ctx->asyncResp = std::make_shared<bmcweb::AsyncResp>();
    boost::beast::http::fields fields;
    fields.set(boost::beast::http::field::content_disposition,
               R"(form-data; name="UpdateFile"; filename="nv\"fw.fwpkg")");

    ctx->onHeadersComplete(ctx, fields, 0);

    // A quote would otherwise terminate the forwarded Content-Disposition
    // early when the request is relayed to a satellite.
    EXPECT_EQ(ctx->package.name.find('"'), std::string::npos);
    EXPECT_EQ(ctx->package.name.find('\\'), std::string::npos);
}

TEST(GetUpdateMessage, RendersTypedNvidiaUpdateMessage)
{
    std::vector<std::string> args{"HGX_FW_BMC_0", "512", "1024"};

    nlohmann::json message =
        getUpdateMessage("NvidiaUpdate.1.3.FirmwareDownloadTimedOut", args);

    EXPECT_EQ(message["MessageId"],
              "NvidiaUpdate.1.4.FirmwareDownloadTimedOut");
    EXPECT_EQ(message["MessageArgs"], args);
    EXPECT_EQ(message["MessageSeverity"], "Critical");
    EXPECT_EQ(message["Message"],
              "Firmware download for component 'HGX_FW_BMC_0' timed out "
              "because the device stopped requesting data after the BMC sent "
              "512 of 1024 bytes.");
    EXPECT_FALSE(message["Resolution"].get<std::string>().empty());
}

TEST(GetUpdateMessage, RejectsUnknownNvidiaUpdateMessage)
{
    std::vector<std::string> args;
    EXPECT_TRUE(
        getUpdateMessage("NvidiaUpdate.1.0.NotInRegistry", args).empty());
}

// Standby-power device error propagated by phosphor-logging and forwarded by
// pldm into the FWUpdate namespace. It used to render as a bare
// {Resolution, MessageSeverity, Oem} object with no MessageId.
TEST(GetUpdateMessage, FallsBackToRegistryForUnmappedMessageId)
{
    // pldm splits REDFISH_MESSAGE_ARGS on ',' so arg 2 keeps its leading space.
    std::vector<std::string> args{
        "HGX_CPU_0",
        " Device not powered on as the system is in standby power"};

    nlohmann::json message =
        getUpdateMessage("ResourceEvent.1.1.ResourceStateChanged", args);

    ASSERT_FALSE(message.empty());
    EXPECT_EQ(message["@odata.type"], "#Message.v1_1_1.Message");
    EXPECT_EQ(message["MessageId"], "ResourceEvent.1.1.ResourceStateChanged");
    EXPECT_EQ(message["MessageArgs"],
              nlohmann::json::array(
                  {"HGX_CPU_0",
                   "Device not powered on as the system is in standby power"}));
    EXPECT_EQ(message["Message"],
              "The state of resource `HGX_CPU_0` has changed to Device not "
              "powered on as the system is in standby power.");
    EXPECT_TRUE(message.contains("MessageSeverity"));
    EXPECT_TRUE(message.contains("Resolution"));
}

TEST(GetUpdateMessage, RejectsMessageIdUnknownToAllRegistries)
{
    std::vector<std::string> args{"x"};
    EXPECT_TRUE(getUpdateMessage("NoSuchRegistry.1.0.NoSuchKey", args).empty());
    EXPECT_TRUE(getUpdateMessage("ResourceEvent.1.0.NoSuchKey", args).empty());
    EXPECT_TRUE(getUpdateMessage("", args).empty());
}

TEST(ParseRfaUri, EmptyUriReturnsError)
{
    EXPECT_EQ(parseRfaUri(""), TargetType::Error);
}

TEST(ParseRfaUri, UnparseableUriReturnsError)
{
    // Invalid percent-encoding can't be parsed as a relative ref.
    EXPECT_EQ(parseRfaUri("/redfish/v1/Chassis/%zz"), TargetType::Error);
}

// A prefixed target routes to the satellite only when aggregation is built.
constexpr TargetType prefixedTargetType =
    BMCWEB_REDFISH_AGGREGATION ? TargetType::Satellite : TargetType::Local;

TEST(ParseRfaUri, AggregationPrefixIsHgx)
{
    EXPECT_EQ(BMCWEB_REDFISH_AGGREGATION_PREFIX, "HGX");
}

TEST(ParseRfaUri, FormerDefaultPrefixIsLocal)
{
    EXPECT_EQ(parseRfaUri("/redfish/v1/Chassis/5B247A_Baseboard_0"),
              TargetType::Local);
    EXPECT_EQ(
        parseRfaUri("/redfish/v1/UpdateService/FirmwareInventory/5B247A_FW_0"),
        TargetType::Local);
}

TEST(ParseRfaUri, HmcChassisTargetOmitsTargets)
{
    std::string uri =
        std::format("/redfish/v1/Chassis/{}", BMCWEB_RFA_HMC_UPDATE_TARGET);
    EXPECT_EQ(parseRfaUri(uri), TargetType::SatelliteOmitTargets);
}

TEST(ParseRfaUri, AggregationPrefixedChassisIsSatellite)
{
    // A chassis whose id carries the aggregation prefix (but isn't the HMC
    // update target) routes to a satellite BMC.
    std::string uri = std::format("/redfish/v1/Chassis/{}_Baseboard_0",
                                  BMCWEB_REDFISH_AGGREGATION_PREFIX);
    EXPECT_EQ(parseRfaUri(uri), prefixedTargetType);
}

TEST(ParseRfaUri, UnprefixedChassisIsLocal)
{
    EXPECT_EQ(parseRfaUri("/redfish/v1/Chassis/Baseboard_0"),
              TargetType::Local);
}

TEST(ParseRfaUri, HmcManagerTargetOmitsTargets)
{
    std::string uri =
        std::format("/redfish/v1/Managers/{}", BMCWEB_RFA_HMC_UPDATE_TARGET);
    EXPECT_EQ(parseRfaUri(uri), TargetType::SatelliteOmitTargets);
}

TEST(ParseRfaUri, NonHmcManagerIsLocal)
{
    EXPECT_EQ(parseRfaUri("/redfish/v1/Managers/bmc"), TargetType::Local);
}

TEST(ParseRfaUri, AggregationPrefixedSoftwareInventoryIsSatellite)
{
    std::string uri =
        std::format("/redfish/v1/UpdateService/SoftwareInventory/{}_FW_0",
                    BMCWEB_REDFISH_AGGREGATION_PREFIX);
    EXPECT_EQ(parseRfaUri(uri), prefixedTargetType);
}

TEST(ParseRfaUri, UnprefixedSoftwareInventoryIsLocal)
{
    EXPECT_EQ(parseRfaUri("/redfish/v1/UpdateService/SoftwareInventory/FW_0"),
              TargetType::Local);
}

TEST(ParseRfaUri, UnsupportedResourceUriIsInvalid)
{
    EXPECT_EQ(parseRfaUri("/redfish/v1/Systems/system"), TargetType::Invalid);
}

TEST(ParseRfaUri, PathTraversalUriIsInvalid)
{
    EXPECT_EQ(parseRfaUri("/redfish/v1/Chassis/HGX_Chassis_0/../FW_BMC_0"),
              TargetType::Invalid);
    EXPECT_EQ(parseRfaUri("/redfish/v1/./UpdateService/FirmwareInventory/fw0"),
              TargetType::Invalid);
}

TEST(ParseRfaUri, ExtraSegmentIsInvalid)
{
    EXPECT_EQ(
        parseRfaUri("/redfish/v1/UpdateService/FirmwareInventory/fw0/extra"),
        TargetType::Invalid);
}

TEST(ParseRfaUri, RelativeUriIsInvalid)
{
    EXPECT_EQ(parseRfaUri("redfish/v1/UpdateService/FirmwareInventory/fw0"),
              TargetType::Invalid);
}

TEST(ParseRfaUri, TrailingSlashFirmwareInventoryIsLocal)
{
    EXPECT_EQ(parseRfaUri("/redfish/v1/UpdateService/FirmwareInventory/fw0/"),
              TargetType::Local);
}

TEST(StartRequest, UnrecognizedTargetReportsFirmwareUpdateTargetInvalid)
{
    auto ctx = makeCtx();
    std::shared_ptr<bmcweb::AsyncResp> asyncResp = ctx->asyncResp;
    ctx->multiRet.params.targets =
        std::vector<std::string>{"/redfish/v1/Chassis/HGX_Chassis_0/../FW_0"};

    ctx->startRequest(0);

    EXPECT_EQ(ctx->state, UpdateCtx::State::UPDATE_COMPLETE_ERROR);
    EXPECT_EQ(errorMessage(asyncResp->res)["MessageId"],
              "NvidiaUpdate.1.4.FirmwareUpdateTargetInvalid");
    EXPECT_EQ(errorMessage(asyncResp->res)["MessageArgs"][0],
              "/redfish/v1/Chassis/HGX_Chassis_0/../FW_0");
}

TEST(StartRequest, UnparseableTargetReportsActionParameterValueConflict)
{
    auto ctx = makeCtx();
    std::shared_ptr<bmcweb::AsyncResp> asyncResp = ctx->asyncResp;
    ctx->multiRet.params.targets =
        std::vector<std::string>{"/redfish/v1/Chassis/%zz"};

    ctx->startRequest(0);

    EXPECT_EQ(ctx->state, UpdateCtx::State::UPDATE_COMPLETE_ERROR);
    EXPECT_EQ(errorMessage(asyncResp->res)["MessageId"],
              "Base.1.21.ActionParameterValueConflict");
}

TEST(ParseRfaUri, UnprefixedFirmwareInventoryIsLocal)
{
    EXPECT_EQ(parseRfaUri("/redfish/v1/UpdateService/FirmwareInventory/fw0"),
              TargetType::Local);
}

TEST(ParseRfaUri, AggregationPrefixedFirmwareInventoryIsSatellite)
{
    std::string uri =
        std::format("/redfish/v1/UpdateService/FirmwareInventory/{}_FW_BMC_0",
                    BMCWEB_REDFISH_AGGREGATION_PREFIX);
    EXPECT_EQ(parseRfaUri(uri), prefixedTargetType);
}

TEST(ParseRfaUri, AggregationPrefixedManagerIsLocal)
{
    // Only the HMC target gets special treatment; other (aggregation-prefixed)
    // manager IDs fall through and are treated as local.
    std::string uri = std::format("/redfish/v1/Managers/{}_bmc",
                                  BMCWEB_REDFISH_AGGREGATION_PREFIX);
    EXPECT_EQ(parseRfaUri(uri), TargetType::Local);
}

TEST(SetHeaders, WithForceUpdateFalse)
{
    auto ctx = makeCtx();
    std::string boundary(ctx->multipartSerializer.getBoundary());
    ctx->multiRet.params.forceUpdate = false;

    ctx->setHeaders({});

    EXPECT_EQ(ctx->pendingWriteBuffer,
              expectedSetHeadersOutput(boundary, R"({"ForceUpdate":false})"));
}

TEST(SetHeaders, WithTargetsAndApplyTime)
{
    auto ctx = makeCtx();
    std::string boundary(ctx->multipartSerializer.getBoundary());
    ctx->multiRet.params.applyTime = "OnReset";

    ctx->setHeaders({"target1"});

    EXPECT_EQ(
        ctx->pendingWriteBuffer,
        expectedSetHeadersOutput(
            boundary,
            R"({"@Redfish.OperationApplyTime":"OnReset","Targets":["target1"]})"));
}

TEST(HandleStartUpdateError, UnreachableUpdateAgentIsRetryable)
{
    for (std::string_view name : updateAgentUnreachableErrors)
    {
        auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
        handleStartUpdateError(asyncResp, name, "nvfw_release.fwpkg");
        // The agent never saw the request, so this is transient, not a
        // service failure.
        EXPECT_EQ(asyncResp->res.resultInt(), 503) << name;
        EXPECT_EQ(errorMessage(asyncResp->res)["MessageId"],
                  "Base.1.21.ServiceTemporarilyUnavailable")
            << name;
        EXPECT_EQ(asyncResp->res.getHeaderValue("Retry-After"), "60") << name;
    }
}

TEST(HandleStartUpdateError, InvalidImageStaysAClientError)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    handleStartUpdateError(
        asyncResp, "xyz.openbmc_project.Software.Update.Error.InvalidImage",
        "nvfw_release.fwpkg");

    // The package itself is bad; telling the client to retry later would be
    // misleading.
    EXPECT_EQ(asyncResp->res.resultInt(), 400);
}

TEST(HandleStartUpdateError, AgentRejectionReportsInitiationError)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    handleStartUpdateError(asyncResp, "xyz.openbmc_project.Some.Other.Error",
                           "nvfw_release.fwpkg");

    // The agent answered and refused the request; bmcweb itself did not fail.
    EXPECT_EQ(asyncResp->res.resultInt(), 503);
    EXPECT_EQ(errorMessage(asyncResp->res)["MessageId"],
              "NvidiaUpdate.1.4.FirmwareUpdateInitiationError");
    EXPECT_EQ(errorMessage(asyncResp->res)["MessageArgs"][0],
              "nvfw_release.fwpkg");
}

TEST(PLDMUpdateCtx, EmptyPackageIsRejectedBeforeDispatch)
{
    std::error_code ec;
    crow::Request req("", ec);
    task::Payload payload(req);
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    boost::asio::local::stream_protocol::socket socket(getIoContext());
    bool failed = false;
    auto ctx = std::make_shared<PLDMUpdateCtx>(
        asyncResp, std::move(payload), std::move(socket), "OnReset", false,
        std::vector<sdbusplus::object_path>{},
        FirmwarePackageInfo{"nvfw_release.fwpkg", 0}, false, []() {},
        [&failed]() { failed = true; });
    redfish::fwUpdateInProgress = false;

    // Nothing was written to the staging file.
    ctx->doUpdate();

    EXPECT_TRUE(failed);
    EXPECT_EQ(asyncResp->res.resultInt(), 400);
    EXPECT_EQ(errorMessage(asyncResp->res)["MessageId"],
              "NvidiaUpdate.1.4.FirmwarePackageEmpty");
    EXPECT_EQ(errorMessage(asyncResp->res)["MessageArgs"][0],
              "nvfw_release.fwpkg");
    // The update guard is not claimed for a request that is rejected.
    EXPECT_FALSE(redfish::fwUpdateInProgress);
}

TEST(ErrorHandler, AlwaysReturnsSuccess)
{
    EXPECT_FALSE(errorHandler(200));
    EXPECT_FALSE(errorHandler(404));
    EXPECT_FALSE(errorHandler(500));
}

TEST(PLDMUpdateCtx, DoesNotStartUpdateAfterRequestFailure)
{
    std::error_code ec;
    crow::Request req("", ec);
    task::Payload payload(req);
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    boost::asio::local::stream_protocol::socket socket(getIoContext());
    auto ctx = std::make_shared<PLDMUpdateCtx>(
        asyncResp, std::move(payload), std::move(socket), "xyz", false,
        std::vector<sdbusplus::object_path>{}, FirmwarePackageInfo{}, false,
        []() {}, []() {});
    redfish::fwUpdateInProgress = false;
    messages::unrecognizedRequestBody(asyncResp->res);

    ctx->gotBytes(boost::asio::error::eof, 0);

    EXPECT_FALSE(redfish::fwUpdateInProgress);
}

TEST(UpdateCtxDestroy, ResponseCallbacksDoNotKeepContextAlive)
{
    auto ctx = makeCtx();
    std::weak_ptr<UpdateCtx> weak = ctx;
    std::function<void()> ready = ctx->responseReadyCallback();
    std::function<void()> fail = ctx->failResponseCallback();

    ctx.reset();

    EXPECT_TRUE(weak.expired());
    ready();
    fail();
}

TEST(UpdateCtxDestroy, PldmIgnoresEofBeforeUploadComplete)
{
    auto ctx = makeCtx();
    std::error_code ec;
    crow::Request req("", ec);
    task::Payload payload(req);
    boost::asio::local::stream_protocol::socket socket(getIoContext());
    auto pldm = std::make_shared<PLDMUpdateCtx>(
        std::make_shared<bmcweb::AsyncResp>(), std::move(payload),
        std::move(socket), "xyz", false, std::vector<sdbusplus::object_path>{},
        FirmwarePackageInfo{}, false, []() {}, []() {}, nullptr,
        ctx->uploadComplete);
    redfish::fwUpdateInProgress = false;

    // Upload dropped mid-file.
    ctx.reset();
    pldm->gotBytes(boost::asio::error::eof, 0);

    EXPECT_FALSE(redfish::fwUpdateInProgress);
}

TEST(UpdateCtxDestroy, UploadCompleteOnlyAfterWholeFile)
{
    auto ctx = makeCtx();
    ctx->parseComplete = true;
    ctx->state = UpdateCtx::State::UPDATE_COMPLETE_ERROR;
    *ctx->uploadComplete = true;
    ctx->closeSendSocketIfReady();
    EXPECT_FALSE(*ctx->uploadComplete);
    EXPECT_FALSE(ctx->fileSendSocket.is_open());

    auto ok = makeCtx();
    ok->parseComplete = true;
    ok->state = UpdateCtx::State::UPDATE_COMPLETE;
    ok->closeSendSocketIfReady();
    EXPECT_TRUE(*ok->uploadComplete);
    EXPECT_FALSE(ok->fileSendSocket.is_open());
}

TEST(PutBytesToHttpClient, BuffersBeforeFileDataState)
{
    auto ctx = makeCtx();
    // Default state is WAITING_FOR_PART_HEADERS — not yet ready
    // to stream, so data must land in pendingWriteBuffer.
    ctx->putBytesToHttpClient("hello");
    EXPECT_EQ(ctx->pendingWriteBuffer, "hello");
    ctx->putBytesToHttpClient(" world");
    EXPECT_EQ(ctx->pendingWriteBuffer, "hello world");
}

TEST(PutBytesToHttpClient, AppendsWhenSocketInUse)
{
    auto ctx = makeCtx();
    ctx->state = UpdateCtx::State::WAITING_FOR_UPDATE_FILE_DATA;
    ctx->socketInUse = true;

    ctx->putBytesToHttpClient("chunk1");
    ctx->putBytesToHttpClient("chunk2");

    EXPECT_EQ(ctx->pendingWriteBuffer, "chunk1chunk2");
}

TEST(OnDataAvailable, AccumulatesUpdateParametersData)
{
    auto ctx = makeCtx();
    ctx->state = UpdateCtx::State::WAITING_FOR_UPDATE_PARAMETERS_DATA;

    ctx->onDataAvailable(ctx, "part1");
    ctx->onDataAvailable(ctx, "part2");

    EXPECT_EQ(ctx->updateParametersString, "part1part2");
    EXPECT_EQ(ctx->state, UpdateCtx::State::WAITING_FOR_UPDATE_PARAMETERS_DATA);
}

TEST(OnDataAvailable, BuffersUpdateFileDataBeforeUpdateStarted)
{
    auto ctx = makeCtx();
    ctx->state = UpdateCtx::State::WAITING_FOR_UPDATE_FILE_DATA;
    ctx->updateStarted = false;

    ctx->onDataAvailable(ctx, "fw data");

    EXPECT_EQ(ctx->pendingFileDataBuffer, "fw data");
}

TEST(OnDataAvailable, RejectsOversizedUpdateParametersData)
{
    auto ctx = makeCtx();
    ctx->asyncResp = std::make_shared<bmcweb::AsyncResp>();
    ctx->state = UpdateCtx::State::WAITING_FOR_UPDATE_PARAMETERS_DATA;

    // Just under the 8192-byte limit.
    ctx->onDataAvailable(ctx, std::string(8000, 'x'));
    EXPECT_EQ(ctx->state, UpdateCtx::State::WAITING_FOR_UPDATE_PARAMETERS_DATA);

    // One more chunk that pushes past the limit fails the request.
    ctx->onDataAvailable(ctx, std::string(200, 'y'));
    EXPECT_EQ(ctx->state, UpdateCtx::State::UPDATE_COMPLETE_ERROR);
    EXPECT_EQ(ctx->asyncResp->res.resultInt(), 400);
    EXPECT_EQ(errorMessage(ctx->asyncResp->res)["MessageId"],
              "Base.1.21.UnrecognizedRequestBody");
}

TEST(OnDataAvailable, BuffersPendingFileDataWhileWaitingForSatInfo)
{
    auto ctx = makeCtx();
    ctx->state = UpdateCtx::State::WAITING_FOR_SAT_CONTROLLER_INFO_COMPLETE;

    ctx->onDataAvailable(ctx, "file chunk 1");
    ctx->onDataAvailable(ctx, " file chunk 2");

    EXPECT_EQ(ctx->pendingFileDataBuffer, "file chunk 1 file chunk 2");
}

TEST(OnSectionComplete, SetsFileSectionCompleteWhenWaitingForSatInfo)
{
    auto ctx = makeCtx();
    ctx->state = UpdateCtx::State::WAITING_FOR_SAT_CONTROLLER_INFO_COMPLETE;
    EXPECT_FALSE(ctx->fileSectionComplete);

    ctx->onSectionComplete(ctx);

    EXPECT_TRUE(ctx->fileSectionComplete);
    EXPECT_EQ(ctx->state,
              UpdateCtx::State::WAITING_FOR_SAT_CONTROLLER_INFO_COMPLETE);
}

TEST(OnSectionComplete, SetsFileSectionCompleteWhenUpdateNotStarted)
{
    auto ctx = makeCtx();
    ctx->state = UpdateCtx::State::WAITING_FOR_UPDATE_FILE_DATA;
    EXPECT_FALSE(ctx->fileSectionComplete);

    ctx->onSectionComplete(ctx);

    EXPECT_TRUE(ctx->fileSectionComplete);
    EXPECT_EQ(ctx->state, UpdateCtx::State::WAITING_FOR_UPDATE_FILE_DATA);
}

TEST(OnSectionComplete, TransitionsToUpdateCompleteFromFileDataState)
{
    auto ctx = makeCtx();
    ctx->state = UpdateCtx::State::WAITING_FOR_UPDATE_FILE_DATA;
    ctx->updateStarted = true;

    ctx->onSectionComplete(ctx);

    EXPECT_EQ(ctx->state, UpdateCtx::State::UPDATE_COMPLETE);
}

TEST(OnHeadersComplete, InvalidApplyTimeReturnsSingleError)
{
    auto ctx = makeCtx();
    ctx->asyncResp = std::make_shared<bmcweb::AsyncResp>();
    ctx->multiRet.params.applyTime = "Invalid";
    ctx->updateParametersReceived = true;
    ctx->state = UpdateCtx::State::WAITING_FOR_PART_HEADERS;

    boost::beast::http::fields fileFields;
    fileFields.set(boost::beast::http::field::content_disposition,
                   "form-data; name=\"UpdateFile\"");

    // The apply-time gate rejects the bad value once and stops; the flow must
    // not fall through to startRequest()/localUpdate() and emit it a second
    // time.
    ctx->onHeadersComplete(ctx, fileFields, 0);

    EXPECT_EQ(ctx->state, UpdateCtx::State::UPDATE_COMPLETE_ERROR);
    EXPECT_EQ(
        ctx->asyncResp->res.jsonValue["ApplyTime@Message.ExtendedInfo"].size(),
        1U);
}

TEST(OnParseComplete, InvalidApplyTimeIsNotReportedTwice)
{
    auto ctx = makeCtx();
    // onParseComplete() releases ctx->asyncResp once the error is final, so
    // hold our own reference to inspect the response afterwards.
    std::shared_ptr<bmcweb::AsyncResp> asyncResp = ctx->asyncResp;
    ctx->multiRet.params.applyTime = "Invalid";
    ctx->updateParametersReceived = true;
    ctx->state = UpdateCtx::State::WAITING_FOR_PART_HEADERS;

    boost::beast::http::fields fileFields;
    fileFields.set(boost::beast::http::field::content_disposition,
                   "form-data; name=\"UpdateFile\"");

    ctx->onHeadersComplete(ctx, fileFields, 0);
    // The request has already failed; finishing the body must not re-run the
    // apply-time gate and append the message a second time.
    ctx->onParseComplete(ctx);

    EXPECT_EQ(ctx->state, UpdateCtx::State::UPDATE_COMPLETE_ERROR);
    EXPECT_EQ(asyncResp->res.jsonValue["ApplyTime@Message.ExtendedInfo"].size(),
              1U);
}

TEST(OnParseComplete, MissingUpdateFileReturnsErrorNotHang)
{
    auto ctx = makeCtx();
    ctx->asyncResp = std::make_shared<bmcweb::AsyncResp>();
    ctx->updateParametersReceived = true;
    ctx->state = UpdateCtx::State::WAITING_FOR_PART_HEADERS;

    ctx->onParseComplete(ctx);

    EXPECT_EQ(ctx->state, UpdateCtx::State::UPDATE_COMPLETE_ERROR);
}

TEST(OnParseComplete, SetsParseCompleteFlag)
{
    auto ctx = makeCtx();
    ctx->state = UpdateCtx::State::UPDATE_COMPLETE;
    EXPECT_FALSE(ctx->parseComplete);

    ctx->onParseComplete(ctx);

    EXPECT_TRUE(ctx->parseComplete);
}

TEST(CloseSendSocketIfReady, DoesNotCloseWhenParseNotComplete)
{
    auto ctx = makeCtx();
    ctx->state = UpdateCtx::State::UPDATE_COMPLETE;
    // parseComplete defaults to false

    ctx->closeSendSocketIfReady();

    EXPECT_TRUE(ctx->fileSendSocket.is_open());
}

TEST(CloseSendSocketIfReady, DoesNotCloseWhenSocketInUse)
{
    auto ctx = makeCtx();
    ctx->parseComplete = true;
    ctx->socketInUse = true;
    ctx->state = UpdateCtx::State::UPDATE_COMPLETE;

    ctx->closeSendSocketIfReady();

    EXPECT_TRUE(ctx->fileSendSocket.is_open());
}

TEST(CloseSendSocketIfReady, DoesNotCloseWhenPendingDataExists)
{
    auto ctx = makeCtx();
    ctx->parseComplete = true;
    ctx->pendingWriteBuffer = "pending";
    ctx->state = UpdateCtx::State::UPDATE_COMPLETE;

    ctx->closeSendSocketIfReady();

    EXPECT_TRUE(ctx->fileSendSocket.is_open());
}

TEST(CloseSendSocketIfReady, DoesNotCloseInNonTerminalState)
{
    auto ctx = makeCtx();
    ctx->parseComplete = true;
    ctx->state = UpdateCtx::State::WAITING_FOR_UPDATE_FILE_DATA;

    ctx->closeSendSocketIfReady();

    EXPECT_TRUE(ctx->fileSendSocket.is_open());
}

TEST(CloseSendSocketIfReady, ClosesSocketWhenAllConditionsMet)
{
    auto ctx = makeCtx();
    ctx->parseComplete = true;
    ctx->socketInUse = false;
    ctx->state = UpdateCtx::State::UPDATE_COMPLETE;
    // pendingWriteBuffer is empty by default

    EXPECT_TRUE(ctx->fileSendSocket.is_open());
    ctx->closeSendSocketIfReady();
    EXPECT_FALSE(ctx->fileSendSocket.is_open());
}

TEST(CloseSendSocketIfReady, ClosesSocketOnUpdateCompleteError)
{
    auto ctx = makeCtx();
    ctx->parseComplete = true;
    ctx->socketInUse = false;
    ctx->state = UpdateCtx::State::UPDATE_COMPLETE_ERROR;

    ctx->closeSendSocketIfReady();

    EXPECT_FALSE(ctx->fileSendSocket.is_open());
}

TEST(ReleaseClientResponseIfReady, RetainsResponseWhenOnlyResponseReady)
{
    size_t completionCount = 0;
    auto ctx = makeCtx();
    ctx->asyncResp = std::make_shared<bmcweb::AsyncResp>();
    ctx->asyncResp->res.setCompleteRequestHandler(
        [&completionCount](crow::Response&) { completionCount++; });
    ctx->responseReady = true;

    ctx->releaseClientResponseIfReady();

    ASSERT_TRUE(ctx->asyncResp);
    EXPECT_FALSE(ctx->asyncResp->res.isCompleted());
    EXPECT_EQ(completionCount, 0U);
}

TEST(ReleaseClientResponseIfReady, RetainsResponseWhenOnlyParseComplete)
{
    size_t completionCount = 0;
    auto ctx = makeCtx();
    ctx->asyncResp = std::make_shared<bmcweb::AsyncResp>();
    ctx->asyncResp->res.setCompleteRequestHandler(
        [&completionCount](crow::Response&) { completionCount++; });
    ctx->parseComplete = true;

    ctx->releaseClientResponseIfReady();

    ASSERT_TRUE(ctx->asyncResp);
    EXPECT_FALSE(ctx->asyncResp->res.isCompleted());
    EXPECT_EQ(completionCount, 0U);
}

TEST(ReleaseClientResponseIfReady,
     ReleasesResponseWhenResponseReadyAndParseComplete)
{
    size_t completionCount = 0;
    auto ctx = makeCtx();
    ctx->asyncResp = std::make_shared<bmcweb::AsyncResp>();
    ctx->asyncResp->res.setCompleteRequestHandler(
        [&completionCount](crow::Response&) { completionCount++; });
    std::weak_ptr<bmcweb::AsyncResp> weakResp = ctx->asyncResp;
    ctx->responseReady = true;
    ctx->parseComplete = true;

    ctx->releaseClientResponseIfReady();

    EXPECT_FALSE(ctx->asyncResp);
    EXPECT_TRUE(weakResp.expired());
    EXPECT_EQ(completionCount, 1U);
}

TEST(FailClientResponse, SetsErrorStateAndMarksResponseReady)
{
    auto ctx = makeCtx();
    ctx->asyncResp = std::make_shared<bmcweb::AsyncResp>();

    ctx->failClientResponse();

    EXPECT_EQ(ctx->state, UpdateCtx::State::UPDATE_COMPLETE_ERROR);
    EXPECT_TRUE(ctx->responseReady);
}

TEST(OnParseError, ReturnsBadRequestAfterBodyIsConsumed)
{
    auto ctx = makeCtx();
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    ctx->asyncResp = asyncResp;

    ctx->onParseError(ctx, ParserError::ERROR_BOUNDARY_FORMAT);

    EXPECT_EQ(asyncResp->res.resultInt(), 400);
    EXPECT_EQ(ctx->state, UpdateCtx::State::UPDATE_COMPLETE_ERROR);
    EXPECT_TRUE(ctx->responseReady);
    EXPECT_FALSE(ctx->parseComplete);
    EXPECT_TRUE(ctx->asyncResp);

    ctx->onParseComplete(ctx);

    EXPECT_TRUE(ctx->parseComplete);
    EXPECT_FALSE(ctx->asyncResp);
}

TEST(HandleMultipartHeaders, MalformedBodyReturnsBadRequest)
{
    constexpr std::string_view malformedBody = "--x--\r\n";
    std::error_code reqEc;
    crow::Request req("", reqEc);
    req.addHeader(boost::beast::http::field::content_type,
                  "multipart/form-data; boundary=x");
    req.addHeader(boost::beast::http::field::content_length,
                  std::to_string(malformedBody.size()));
    size_t completionCount = 0;
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    asyncResp->res.setCompleteRequestHandler(
        [&completionCount](crow::Response&) { completionCount++; });

    handleUpdateServiceMultipartUpdatePostHeaders(req, asyncResp);
    bmcweb::HttpBody::reader reader(req.req.base(), req.req.body());
    boost::beast::error_code ec;
    reader.init(malformedBody.size(), ec);
    ASSERT_FALSE(ec);

    EXPECT_EQ(reader.put(boost::asio::buffer(malformedBody), ec),
              malformedBody.size());
    EXPECT_FALSE(ec);
    reader.finish(ec);
    EXPECT_FALSE(ec);
    EXPECT_EQ(asyncResp->res.resultInt(), 400);

    asyncResp.reset();
    EXPECT_EQ(completionCount, 1U);
}

TEST(OnDataAvailable, DiscardsDataInTerminalState)
{
    auto ctx = makeCtx();
    ctx->state = UpdateCtx::State::UPDATE_COMPLETE;

    ctx->onDataAvailable(ctx, "late data");

    EXPECT_TRUE(ctx->pendingWriteBuffer.empty());
    EXPECT_TRUE(ctx->pendingFileDataBuffer.empty());
    EXPECT_TRUE(ctx->updateParametersString.empty());
}

TEST(AfterWritePartialData, ErrorDiscardsBodyAndResumesReads)
{
    auto ctx = makeCtx();
    ctx->state = UpdateCtx::State::WAITING_FOR_UPDATE_FILE_DATA;
    bool resumed = false;
    ctx->resumeReadCb = [&resumed]() { resumed = true; };

    boost::beast::error_code ec =
        boost::system::errc::make_error_code(boost::system::errc::broken_pipe);
    ctx->afterWritePartialData(ctx, ec, 0);

    EXPECT_EQ(ctx->state, UpdateCtx::State::UPDATE_COMPLETE_ERROR);
    EXPECT_TRUE(resumed);
}

boost::beast::http::fields makePartFields(std::string_view partName)
{
    boost::beast::http::fields fields;
    fields.set(boost::beast::http::field::content_disposition,
               std::format("form-data; name=\"{}\"", partName));
    return fields;
}

boost::beast::http::fields makeUpdateParametersFields()
{
    boost::beast::http::fields fields = makePartFields("UpdateParameters");
    fields.set(boost::beast::http::field::content_type, "application/json");
    return fields;
}

void completeUpdateParameters(const std::shared_ptr<UpdateCtx>& ctx,
                              std::string_view parameters)
{
    ctx->onHeadersComplete(ctx, makeUpdateParametersFields(), 0);
    ctx->onDataAvailable(ctx, parameters);
    ctx->onSectionComplete(ctx);
}

TEST(MultipartPartOrder, UpdateParametersFirstWaitsForUpdateFile)
{
    auto ctx = makeCtx();
    ctx->asyncResp = std::make_shared<bmcweb::AsyncResp>();

    ctx->onHeadersComplete(ctx, makeUpdateParametersFields(), 0);
    ctx->onDataAvailable(ctx, R"({"ForceUpdate":)");
    ctx->onDataAvailable(ctx, "true}");
    ctx->onSectionComplete(ctx);

    EXPECT_TRUE(ctx->updateParametersReceived);
    EXPECT_EQ(ctx->multiRet.params.forceUpdate, std::optional<bool>{true});
    EXPECT_EQ(ctx->state, UpdateCtx::State::WAITING_FOR_PART_HEADERS);
    EXPECT_FALSE(ctx->stagedUpdateFile);
}

TEST(MultipartPartOrder, UpdateParametersFirstStreamsWithoutStaging)
{
    redfish::fwUpdateInProgress = false;
    auto ctx = makeCtx();
    ctx->asyncResp = std::make_shared<bmcweb::AsyncResp>();
    bool paused = false;
    bool resumed = false;
    ctx->pauseReadCb = [&paused]() { paused = true; };
    ctx->resumeReadCb = [&resumed]() { resumed = true; };
    completeUpdateParameters(ctx, "{}");

    ctx->onHeadersComplete(ctx, makePartFields("UpdateFile"), 3U);

    EXPECT_TRUE(paused);
    EXPECT_TRUE(resumed);
    EXPECT_TRUE(ctx->isLocal);
    EXPECT_EQ(ctx->state, UpdateCtx::State::WAITING_FOR_UPDATE_FILE_DATA);
    EXPECT_FALSE(ctx->stagedUpdateFile);
}

TEST(MultipartPartOrder, MalformedUpdateParametersFailsBeforeUpdateFile)
{
    auto ctx = makeCtx();
    ctx->asyncResp = std::make_shared<bmcweb::AsyncResp>();

    completeUpdateParameters(ctx, "not-json");

    EXPECT_EQ(ctx->state, UpdateCtx::State::UPDATE_COMPLETE_ERROR);
    EXPECT_FALSE(ctx->updateParametersReceived);
    EXPECT_FALSE(ctx->stagedUpdateFile);
}

TEST(UpdateInProgressGate, LocalUpdateRejectedOnceTargetsKnown)
{
    redfish::fwUpdateInProgress = true;
    auto ctx = makeCtx();
    ctx->asyncResp = std::make_shared<bmcweb::AsyncResp>();
    completeUpdateParameters(ctx, "{}");

    ctx->onHeadersComplete(ctx, makePartFields("UpdateFile"), 3U);
    redfish::fwUpdateInProgress = false;

    EXPECT_EQ(ctx->state, UpdateCtx::State::UPDATE_COMPLETE_ERROR);
    EXPECT_EQ(ctx->asyncResp->res.resultInt(), 409);
    EXPECT_EQ(errorMessage(ctx->asyncResp->res)["MessageId"],
              "NvidiaUpdate.1.4.FirmwareUpdateInProgress");
    EXPECT_EQ(errorMessage(ctx->asyncResp->res)["MessageArgs"][0],
              "/redfish/v1/TaskService/Tasks");
}

TEST(UpdateInProgressGate, HgxAndLocalTargetsConflictOnlyWithAggregation)
{
    redfish::fwUpdateInProgress = true;
    auto ctx = makeCtx();
    ctx->asyncResp = std::make_shared<bmcweb::AsyncResp>();
    completeUpdateParameters(
        ctx,
        R"({"Targets":["/redfish/v1/UpdateService/FirmwareInventory/FW_0",)"
        R"("/redfish/v1/UpdateService/FirmwareInventory/HGX_FW_0"]})");

    ctx->onHeadersComplete(ctx, makePartFields("UpdateFile"), 3U);
    redfish::fwUpdateInProgress = false;

    // Without aggregation both targets are local and reach the local gate.
    EXPECT_EQ(ctx->asyncResp->res.resultInt(),
              BMCWEB_REDFISH_AGGREGATION ? 400U : 409U);
}

TEST(UpdateInProgressGate, SoftwareUpdateRejectedAtDispatch)
{
    std::error_code ec;
    crow::Request req("", ec);
    task::Payload payload(req);
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    boost::asio::local::stream_protocol::socket socket(getIoContext());
    bool failed = false;
    redfish::fwUpdateInProgress = true;

    startSoftwareUpdate(
        asyncResp, std::move(payload), socket, "Immediate", "xyz",
        sdbusplus::object_path("/xyz/openbmc_project/software/x"), "pkg",
        []() {}, [&failed]() { failed = true; });
    redfish::fwUpdateInProgress = false;

    EXPECT_TRUE(failed);
    EXPECT_EQ(asyncResp->res.resultInt(), 409);
    EXPECT_EQ(errorMessage(asyncResp->res)["MessageId"],
              "NvidiaUpdate.1.4.FirmwareUpdateInProgress");
}

TEST(UpdateInProgressGate, PldmUpdateRejectedAtDispatch)
{
    std::error_code ec;
    crow::Request req("", ec);
    task::Payload payload(req);
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    boost::asio::local::stream_protocol::socket socket(getIoContext());
    bool failed = false;
    auto ctx = std::make_shared<PLDMUpdateCtx>(
        asyncResp, std::move(payload), std::move(socket), "xyz", false,
        std::vector<sdbusplus::object_path>{}, FirmwarePackageInfo{}, false,
        []() {}, [&failed]() { failed = true; });
    redfish::fwUpdateInProgress = true;

    ctx->doUpdate();
    redfish::fwUpdateInProgress = false;

    EXPECT_TRUE(failed);
    EXPECT_EQ(asyncResp->res.resultInt(), 409);
    EXPECT_EQ(errorMessage(asyncResp->res)["MessageId"],
              "NvidiaUpdate.1.4.FirmwareUpdateInProgress");
}

TEST(UpdateInProgressGate, HeaderStageDoesNotRejectWhileUpdateInFlight)
{
    // A satellite-targeted update must reach target parsing even while a
    // local update is in flight, so the request may not be rejected before
    // the body (which carries Targets) has been read.
    redfish::fwUpdateInProgress = true;
    std::error_code ec;
    crow::Request req("", ec);
    req.addHeader(boost::beast::http::field::content_type,
                  "multipart/form-data; boundary=aaa");
    req.addHeader(boost::beast::http::field::content_length, "1024");
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();

    handleUpdateServiceMultipartUpdatePostHeaders(req, asyncResp);
    redfish::fwUpdateInProgress = false;

    EXPECT_EQ(asyncResp->res.resultInt(), 200);
    EXPECT_TRUE(asyncResp->res.jsonValue.empty());
}

TEST(MultipartPartOrder, UnknownFirstPartIsRejected)
{
    auto ctx = makeCtx();
    ctx->asyncResp = std::make_shared<bmcweb::AsyncResp>();

    ctx->onHeadersComplete(ctx, makePartFields("UnknownPart"), 0);

    EXPECT_EQ(ctx->state, UpdateCtx::State::UPDATE_COMPLETE_ERROR);
    EXPECT_EQ(ctx->asyncResp->res.resultInt(), 400);
    EXPECT_EQ(errorMessage(ctx->asyncResp->res)["MessageId"],
              "NvidiaUpdate.1.4.MalformedMultipartRequest");
}

TEST(OnDataAvailable, AcceptsExactLimitAndRejectsNextByte)
{
    auto ctx = makeCtx();
    ctx->asyncResp = std::make_shared<bmcweb::AsyncResp>();
    ctx->onHeadersComplete(ctx, makePartFields("UpdateFile"), 0);
    ASSERT_TRUE(ctx->stagedUpdateFile);
    constexpr size_t lastByteOffset = redfish::firmwareImageLimitBytes - 1U;
    ASSERT_EQ(ftruncate(ctx->stagedUpdateFile->fd,
                        static_cast<off_t>(lastByteOffset)),
              0);
    ASSERT_EQ(lseek(ctx->stagedUpdateFile->fd,
                    static_cast<off_t>(lastByteOffset), SEEK_SET),
              static_cast<off_t>(lastByteOffset));

    ctx->onDataAvailable(ctx, "a");
    EXPECT_EQ(ctx->state,
              UpdateCtx::State::WAITING_FOR_UPDATE_FILE_DATA_BEFORE_PARAMETERS);
    EXPECT_EQ(ctx->getStagedUpdateFileSize(),
              std::optional<size_t>{redfish::firmwareImageLimitBytes});

    ctx->onDataAvailable(ctx, "b");
    EXPECT_EQ(ctx->state, UpdateCtx::State::UPDATE_COMPLETE_ERROR);
    EXPECT_EQ(ctx->asyncResp->res.resultInt(), 413);
    EXPECT_EQ(errorMessage(ctx->asyncResp->res)["MessageId"],
              "NvidiaUpdate.1.4.FirmwarePackageSizeExceeded");
}

TEST(OnHeadersComplete, UpdateFileFirstEntersStagingState)
{
    auto ctx = makeCtx();
    ctx->asyncResp = std::make_shared<bmcweb::AsyncResp>();

    ctx->onHeadersComplete(ctx, makePartFields("UpdateFile"), 0);

    EXPECT_EQ(ctx->state,
              UpdateCtx::State::WAITING_FOR_UPDATE_FILE_DATA_BEFORE_PARAMETERS);
}

TEST(OnHeadersComplete, MultipartOverheadDoesNotRejectFileFirstUpload)
{
    auto ctx = makeCtx();
    ctx->asyncResp = std::make_shared<bmcweb::AsyncResp>();
    constexpr size_t remainingBodyIncludingMultipartOverhead =
        redfish::firmwareImageLimitBytes + 1U;

    ctx->onHeadersComplete(ctx, makePartFields("UpdateFile"),
                           remainingBodyIncludingMultipartOverhead);

    EXPECT_EQ(ctx->state,
              UpdateCtx::State::WAITING_FOR_UPDATE_FILE_DATA_BEFORE_PARAMETERS);
    EXPECT_TRUE(ctx->stagedUpdateFile);
}

TEST(OnHeadersComplete, UpdateFileWithWrongContentTypeIsRejected)
{
    auto ctx = makeCtx();
    ctx->asyncResp = std::make_shared<bmcweb::AsyncResp>();

    boost::beast::http::fields fields = makePartFields("UpdateFile");
    fields.set(boost::beast::http::field::content_type, "application/ream");

    ctx->onHeadersComplete(ctx, fields, 0);

    EXPECT_EQ(ctx->state, UpdateCtx::State::UPDATE_COMPLETE_ERROR);
    EXPECT_EQ(ctx->asyncResp->res.resultInt(), 400);
    EXPECT_EQ(ctx->asyncResp->res
                  .jsonValue["error"]["@Message.ExtendedInfo"][0]["MessageId"],
              "NvidiaUpdate.1.4.MalformedMultipartRequest");
}

TEST(OnHeadersComplete, UpdateFileWithOctetStreamContentTypeAccepted)
{
    auto ctx = makeCtx();
    ctx->asyncResp = std::make_shared<bmcweb::AsyncResp>();

    boost::beast::http::fields fields = makePartFields("UpdateFile");
    fields.set(boost::beast::http::field::content_type,
               "application/octet-stream");

    ctx->onHeadersComplete(ctx, fields, 0);

    EXPECT_EQ(ctx->state,
              UpdateCtx::State::WAITING_FOR_UPDATE_FILE_DATA_BEFORE_PARAMETERS);
    EXPECT_TRUE(ctx->stagedUpdateFile);
}

TEST(OnHeadersComplete, SecondUpdateFileAfterStagingRejected)
{
    auto ctx = makeCtx();
    ctx->asyncResp = std::make_shared<bmcweb::AsyncResp>();
    ctx->onHeadersComplete(ctx, makePartFields("UpdateFile"), 0);
    ctx->onSectionComplete(ctx);

    ctx->onHeadersComplete(ctx, makePartFields("UpdateFile"), 0);

    EXPECT_EQ(ctx->state, UpdateCtx::State::UPDATE_COMPLETE_ERROR);
    EXPECT_EQ(ctx->asyncResp->res.resultInt(), 400);
    EXPECT_EQ(errorMessage(ctx->asyncResp->res)["MessageId"],
              "NvidiaUpdate.1.4.MalformedMultipartRequest");
    EXPECT_EQ(errorMessage(ctx->asyncResp->res)["MessageArgs"][0],
              "duplicate UpdateFile part");
}

TEST(OnParseComplete, DuplicateUpdateFileDoesNotStartUpdate)
{
    size_t completionCount = 0;
    auto ctx = makeCtx();
    std::weak_ptr<UpdateCtx> weakCtx = ctx;
    ctx->asyncResp = std::make_shared<bmcweb::AsyncResp>();
    ctx->asyncResp->res.setCompleteRequestHandler(
        [&completionCount](crow::Response&) { completionCount++; });
    ctx->onHeadersComplete(ctx, makePartFields("UpdateFile"), 0);
    ctx->onSectionComplete(ctx);
    ctx->onHeadersComplete(ctx, makePartFields("UpdateFile"), 0);
    ASSERT_EQ(ctx->state, UpdateCtx::State::UPDATE_COMPLETE_ERROR);
    ASSERT_TRUE(ctx->responseReady);
    ASSERT_TRUE(ctx->updateFileHeadersSeen);
    ASSERT_FALSE(ctx->updateStarted);

    ctx->onParseComplete(ctx);

    EXPECT_TRUE(ctx->parseComplete);
    EXPECT_FALSE(ctx->updateStarted);
    EXPECT_FALSE(ctx->asyncResp);
    EXPECT_EQ(completionCount, 1U);

    // The multipart parser releases its UpdateCtx owner after this callback.
    ctx.reset();

    EXPECT_TRUE(weakCtx.expired());
    EXPECT_EQ(completionCount, 1U);
}

TEST(OnDataAvailable, StagesFileFirstDataToMemfd)
{
    auto ctx = makeCtx();
    ctx->asyncResp = std::make_shared<bmcweb::AsyncResp>();
    ctx->onHeadersComplete(ctx, makePartFields("UpdateFile"), 0);

    ctx->onDataAvailable(ctx, "chunk1");
    ctx->onDataAvailable(ctx, "chunk2");

    EXPECT_EQ(ctx->getStagedUpdateFileSize(), std::optional<size_t>{12U});
    EXPECT_EQ(ctx->state,
              UpdateCtx::State::WAITING_FOR_UPDATE_FILE_DATA_BEFORE_PARAMETERS);
}

TEST(OnDataAvailable, RejectsStagedFileOverImageLimit)
{
    auto ctx = makeCtx();
    ctx->asyncResp = std::make_shared<bmcweb::AsyncResp>();
    ctx->onHeadersComplete(ctx, makePartFields("UpdateFile"), 0);
    ASSERT_TRUE(ctx->stagedUpdateFile);
    ASSERT_EQ(ftruncate(ctx->stagedUpdateFile->fd,
                        static_cast<off_t>(redfish::firmwareImageLimitBytes)),
              0);

    ctx->onDataAvailable(ctx, "x");

    EXPECT_EQ(ctx->state, UpdateCtx::State::UPDATE_COMPLETE_ERROR);
    EXPECT_EQ(ctx->asyncResp->res.resultInt(), 413);
    EXPECT_FALSE(ctx->stagedUpdateFile);
    EXPECT_EQ(errorMessage(ctx->asyncResp->res)["MessageId"],
              "NvidiaUpdate.1.4.FirmwarePackageSizeExceeded");
}

TEST(OnDataAvailable, StagingStateWithoutMemfdFailsInsteadOfCrashing)
{
    auto ctx = makeCtx();
    ctx->asyncResp = std::make_shared<bmcweb::AsyncResp>();
    // Force the state without the header step that creates the memfd.
    ctx->state =
        UpdateCtx::State::WAITING_FOR_UPDATE_FILE_DATA_BEFORE_PARAMETERS;

    ctx->onDataAvailable(ctx, "data");

    EXPECT_EQ(ctx->state, UpdateCtx::State::UPDATE_COMPLETE_ERROR);
    EXPECT_EQ(ctx->asyncResp->res.resultInt(), 507);
    EXPECT_EQ(ctx->asyncResp->res
                  .jsonValue["error"]["@Message.ExtendedInfo"][0]["MessageId"],
              "NvidiaUpdate.1.4.FirmwarePackageStagingError");
}

TEST(OnSectionComplete, StagedFileExpectsUpdateParametersNext)
{
    auto ctx = makeCtx();
    ctx->asyncResp = std::make_shared<bmcweb::AsyncResp>();
    ctx->onHeadersComplete(ctx, makePartFields("UpdateFile"), 0);

    ctx->onSectionComplete(ctx);

    EXPECT_TRUE(ctx->stagedUpdateFile);
    EXPECT_EQ(ctx->state, UpdateCtx::State::WAITING_FOR_PART_HEADERS);
}

TEST(OnHeadersComplete, UpdateParametersAcceptedAfterStagedFile)
{
    auto ctx = makeCtx();
    ctx->asyncResp = std::make_shared<bmcweb::AsyncResp>();
    ctx->onHeadersComplete(ctx, makePartFields("UpdateFile"), 0);
    ctx->onSectionComplete(ctx);

    boost::beast::http::fields fields = makeUpdateParametersFields();
    ctx->onHeadersComplete(ctx, fields, 0);

    EXPECT_EQ(ctx->state, UpdateCtx::State::WAITING_FOR_UPDATE_PARAMETERS_DATA);
}

TEST(MultipartPartOrder, FileFirstRejectsParametersWithoutContentType)
{
    auto ctx = makeCtx();
    ctx->asyncResp = std::make_shared<bmcweb::AsyncResp>();
    ctx->onHeadersComplete(ctx, makePartFields("UpdateFile"), 0);
    ctx->onDataAvailable(ctx, "abc");
    ctx->onSectionComplete(ctx);

    ctx->onHeadersComplete(ctx, makePartFields("UpdateParameters"), 0);

    EXPECT_EQ(ctx->state, UpdateCtx::State::UPDATE_COMPLETE_ERROR);
    EXPECT_FALSE(ctx->stagedUpdateFile);
    EXPECT_EQ(ctx->asyncResp->res.resultInt(), 400);
    EXPECT_EQ(ctx->asyncResp->res
                  .jsonValue["error"]["@Message.ExtendedInfo"][0]["MessageId"],
              "NvidiaUpdate.1.4.MalformedMultipartRequest");
}

TEST(MultipartPartOrder, FileFirstRejectsDuplicateUpdateParameters)
{
    auto ctx = makeCtx();
    ctx->asyncResp = std::make_shared<bmcweb::AsyncResp>();
    ctx->onHeadersComplete(ctx, makePartFields("UpdateFile"), 0);
    ctx->onDataAvailable(ctx, "abc");
    ctx->onSectionComplete(ctx);
    completeUpdateParameters(ctx, "{}");
    ASSERT_EQ(ctx->state, UpdateCtx::State::WAITING_FOR_PART_HEADERS);

    ctx->onHeadersComplete(ctx, makeUpdateParametersFields(), 0);

    EXPECT_EQ(ctx->state, UpdateCtx::State::UPDATE_COMPLETE_ERROR);
    EXPECT_FALSE(ctx->stagedUpdateFile);
    EXPECT_EQ(ctx->asyncResp->res.resultInt(), 400);
    EXPECT_EQ(ctx->asyncResp->res
                  .jsonValue["error"]["@Message.ExtendedInfo"][0]["MessageId"],
              "NvidiaUpdate.1.4.MalformedMultipartRequest");
}

TEST(MultipartPartOrder, FileFirstRejectsDuplicateUpdateFile)
{
    auto ctx = makeCtx();
    ctx->asyncResp = std::make_shared<bmcweb::AsyncResp>();
    ctx->onHeadersComplete(ctx, makePartFields("UpdateFile"), 0);
    ctx->onDataAvailable(ctx, "abc");
    ctx->onSectionComplete(ctx);
    completeUpdateParameters(ctx, "{}");
    ASSERT_EQ(ctx->state, UpdateCtx::State::WAITING_FOR_PART_HEADERS);

    ctx->onHeadersComplete(ctx, makePartFields("UpdateFile"), 0);

    EXPECT_EQ(ctx->state, UpdateCtx::State::UPDATE_COMPLETE_ERROR);
    EXPECT_FALSE(ctx->stagedUpdateFile);
    EXPECT_EQ(ctx->asyncResp->res.resultInt(), 400);
    EXPECT_EQ(errorMessage(ctx->asyncResp->res)["MessageId"],
              "NvidiaUpdate.1.4.MalformedMultipartRequest");
    EXPECT_EQ(errorMessage(ctx->asyncResp->res)["MessageArgs"][0],
              "duplicate UpdateFile part");
}

TEST(MultipartPartOrder, EmptyUpdateFileFirstCompletesAfterParameters)
{
    redfish::fwUpdateInProgress = false;
    auto ctx = makeCtx();
    ctx->asyncResp = std::make_shared<bmcweb::AsyncResp>();
    ctx->onHeadersComplete(ctx, makePartFields("UpdateFile"), 0);
    ctx->onSectionComplete(ctx);
    completeUpdateParameters(ctx, "{}");

    ctx->onParseComplete(ctx);

    EXPECT_TRUE(ctx->parseComplete);
    EXPECT_TRUE(ctx->isLocal);
    EXPECT_EQ(ctx->state, UpdateCtx::State::UPDATE_COMPLETE);
    EXPECT_FALSE(ctx->stagedUpdateFile);
    EXPECT_FALSE(ctx->socketInUse);
}

TEST(OnSectionComplete, StagedFileInvalidApplyTimeFails)
{
    auto ctx = makeCtx();
    ctx->asyncResp = std::make_shared<bmcweb::AsyncResp>();
    ctx->onHeadersComplete(ctx, makePartFields("UpdateFile"), 0);
    ctx->onSectionComplete(ctx);
    ctx->onHeadersComplete(ctx, makeUpdateParametersFields(), 0);
    ctx->updateParametersString =
        R"({"@Redfish.OperationApplyTime":"NotATime"})";

    ctx->onSectionComplete(ctx);
    EXPECT_EQ(ctx->state, UpdateCtx::State::WAITING_FOR_PART_HEADERS);
    ctx->onParseComplete(ctx);

    EXPECT_EQ(ctx->state, UpdateCtx::State::UPDATE_COMPLETE_ERROR);
}

TEST(OnSectionComplete, StagedFileValidParamsTransfersMemfdToPldm)
{
    redfish::fwUpdateInProgress = false;
    auto ctx = makeCtx();
    ctx->asyncResp = std::make_shared<bmcweb::AsyncResp>();
    ctx->onHeadersComplete(ctx, makePartFields("UpdateFile"), 0);
    ctx->onDataAvailable(ctx, "abc");
    ctx->onSectionComplete(ctx);
    ASSERT_EQ(ctx->state, UpdateCtx::State::WAITING_FOR_PART_HEADERS);
    ctx->onHeadersComplete(ctx, makeUpdateParametersFields(), 0);
    ctx->updateParametersString = "{}";

    ctx->onSectionComplete(ctx);
    EXPECT_EQ(ctx->state, UpdateCtx::State::WAITING_FOR_PART_HEADERS);
    EXPECT_FALSE(ctx->socketInUse);
    int stagedFd = ctx->stagedUpdateFile->fd;
    ctx->onParseComplete(ctx);

    EXPECT_EQ(ctx->state, UpdateCtx::State::UPDATE_COMPLETE);
    EXPECT_TRUE(ctx->isLocal);
    EXPECT_FALSE(ctx->stagedUpdateFile);
    int copiedFd = dup(stagedFd);
    ASSERT_NE(copiedFd, -1);
    close(copiedFd);
    EXPECT_TRUE(ctx->currentWriteBuffer.empty());
    EXPECT_FALSE(ctx->socketInUse);
}

TEST(OnHeadersComplete, FileFirstThirdPartRejectedBeforeDispatch)
{
    auto ctx = makeCtx();
    ctx->asyncResp = std::make_shared<bmcweb::AsyncResp>();
    ctx->onHeadersComplete(ctx, makePartFields("UpdateFile"), 0);
    ctx->onDataAvailable(ctx, "abc");
    ctx->onSectionComplete(ctx);
    ctx->onHeadersComplete(ctx, makeUpdateParametersFields(), 0);
    ctx->updateParametersString = "{}";
    ctx->onSectionComplete(ctx);

    ASSERT_EQ(ctx->state, UpdateCtx::State::WAITING_FOR_PART_HEADERS);
    ASSERT_FALSE(ctx->socketInUse);

    ctx->onHeadersComplete(ctx, makePartFields("ExtraPart"), 0);

    EXPECT_EQ(ctx->state, UpdateCtx::State::UPDATE_COMPLETE_ERROR);
    EXPECT_FALSE(ctx->isLocal);
    EXPECT_FALSE(ctx->stagedUpdateFile);
    EXPECT_EQ(errorMessage(ctx->asyncResp->res)["MessageId"],
              "NvidiaUpdate.1.4.MalformedMultipartRequest");
}

TEST(OnHeadersComplete, UnexpectedPartAfterDispatchFails)
{
    auto ctx = makeCtx();
    ctx->asyncResp = std::make_shared<bmcweb::AsyncResp>();
    ctx->state = UpdateCtx::State::WAITING_FOR_UPDATE_FILE_DATA;

    ctx->onHeadersComplete(ctx, makePartFields("ExtraPart"), 0);

    EXPECT_EQ(ctx->state, UpdateCtx::State::UPDATE_COMPLETE_ERROR);
    EXPECT_EQ(ctx->asyncResp->res.resultInt(), 400);
    EXPECT_EQ(errorMessage(ctx->asyncResp->res)["MessageId"],
              "NvidiaUpdate.1.4.MalformedMultipartRequest");
}

TEST(OnHeadersComplete, UnexpectedPartDuringSatInfoWaitFails)
{
    auto ctx = makeCtx();
    ctx->asyncResp = std::make_shared<bmcweb::AsyncResp>();
    ctx->state = UpdateCtx::State::WAITING_FOR_SAT_CONTROLLER_INFO_COMPLETE;

    ctx->onHeadersComplete(ctx, makePartFields("UpdateParameters"), 0);

    EXPECT_EQ(ctx->state, UpdateCtx::State::UPDATE_COMPLETE_ERROR);
    EXPECT_EQ(ctx->asyncResp->res.resultInt(), 400);
    EXPECT_EQ(errorMessage(ctx->asyncResp->res)["MessageId"],
              "NvidiaUpdate.1.4.MalformedMultipartRequest");
}

TEST(OnHeadersComplete, TrailingPartAfterCompletionIsRejected)
{
    auto ctx = makeCtx();
    ctx->asyncResp = std::make_shared<bmcweb::AsyncResp>();
    ctx->state = UpdateCtx::State::UPDATE_COMPLETE;

    ctx->onHeadersComplete(ctx, makePartFields("ExtraPart"), 0);

    EXPECT_EQ(ctx->state, UpdateCtx::State::UPDATE_COMPLETE_ERROR);
    EXPECT_EQ(ctx->asyncResp->res.resultInt(), 400);
    EXPECT_EQ(errorMessage(ctx->asyncResp->res)["MessageId"],
              "NvidiaUpdate.1.4.MalformedMultipartRequest");
}

TEST(ReplayStagedFileChunk, AbortsAfterRequestFailureInsteadOfWedging)
{
    auto ctx = makeCtx();
    ctx->asyncResp = std::make_shared<bmcweb::AsyncResp>();
    ctx->onHeadersComplete(ctx, makePartFields("UpdateFile"), 0);
    ctx->onDataAvailable(ctx, "abc");
    ctx->state = UpdateCtx::State::WAITING_FOR_UPDATE_FILE_DATA;
    ctx->startStagedFileReplay();
    ASSERT_EQ(ctx->state, UpdateCtx::State::WAITING_FOR_UPDATE_FILE_DATA);
    ASSERT_TRUE(ctx->socketInUse);

    // An async validation callback fails the request while the first
    // replay write is still in flight.
    ctx->failClientResponse();
    // The write then completes; the pump must stop, not buffer another
    // chunk or overwrite the error state.
    ctx->afterWritePartialData(ctx, {}, 3);

    EXPECT_EQ(ctx->state, UpdateCtx::State::UPDATE_COMPLETE_ERROR);
    EXPECT_FALSE(ctx->stagedUpdateFile);
    EXPECT_TRUE(ctx->pendingWriteBuffer.empty());
}

TEST(SatControllerGetComplete, BailsOutWhenRequestAlreadyFailed)
{
    auto ctx = makeCtx();
    ctx->asyncResp = std::make_shared<bmcweb::AsyncResp>();
    ctx->resumeReadCb = []() {};
    ctx->state = UpdateCtx::State::UPDATE_COMPLETE_ERROR;

    std::unordered_map<std::string, boost::urls::url> satelliteInfo;
    satelliteInfo.emplace(BMCWEB_REDFISH_AGGREGATION_PREFIX,
                          boost::urls::url("https://192.168.1.1:443"));
    ctx->satControllerGetComplete(ctx, {}, 0, boost::system::error_code{},
                                  satelliteInfo);

    EXPECT_EQ(ctx->state, UpdateCtx::State::UPDATE_COMPLETE_ERROR);
}

TEST(OnParseComplete, StagedFileMissingParamsReportsUpdateParametersMissing)
{
    auto ctx = makeCtx();
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    ctx->asyncResp = asyncResp;
    ctx->onHeadersComplete(ctx, makePartFields("UpdateFile"), 0);
    ctx->onSectionComplete(ctx);

    ctx->onParseComplete(ctx);

    EXPECT_EQ(ctx->state, UpdateCtx::State::UPDATE_COMPLETE_ERROR);
    EXPECT_FALSE(ctx->asyncResp);
    EXPECT_NE(asyncResp->res.jsonValue.dump().find("UpdateParameters"),
              std::string::npos);
}

TEST(OnHeadersComplete, UpdateFilePartFileNameNamesThePackage)
{
    auto ctx = makeCtx();
    ctx->asyncResp = std::make_shared<bmcweb::AsyncResp>();
    boost::beast::http::fields fields;
    fields.set(boost::beast::http::field::content_disposition,
               "form-data; name=\"UpdateFile\"; "
               "filename=\"nvfw_release.fwpkg\"");

    ctx->onHeadersComplete(ctx, fields, 0);

    EXPECT_EQ(ctx->package.name, "nvfw_release.fwpkg");
}

TEST(OnHeadersComplete, UpdateFilePartFileNameIsReducedToItsBasename)
{
    auto ctx = makeCtx();
    ctx->asyncResp = std::make_shared<bmcweb::AsyncResp>();
    boost::beast::http::fields fields;
    fields.set(boost::beast::http::field::content_disposition,
               "form-data; name=\"UpdateFile\"; "
               "filename=\"/home/user/images/nvfw_release.fwpkg\"");

    ctx->onHeadersComplete(ctx, fields, 0);

    // A client-supplied path must not be echoed back in the error message.
    EXPECT_EQ(ctx->package.name, "nvfw_release.fwpkg");
}

TEST(OnHeadersComplete, UpdateFilePartFileNameSplitsOnWindowsSeparators)
{
    auto ctx = makeCtx();
    ctx->asyncResp = std::make_shared<bmcweb::AsyncResp>();
    boost::beast::http::fields fields;
    fields.set(boost::beast::http::field::content_disposition,
               "form-data; name=\"UpdateFile\"; "
               "filename=\"C:\\\\images\\\\nvfw_release.fwpkg\"");

    ctx->onHeadersComplete(ctx, fields, 0);

    // std::filesystem::path does not treat '\\' as a separator here, so the
    // directory segments would otherwise survive into the message.
    EXPECT_EQ(ctx->package.name, "nvfw_release.fwpkg");
}

TEST(OnHeadersComplete, UpdateFilePartFileNameOfOnlySeparatorsIsIgnored)
{
    auto ctx = makeCtx();
    ctx->asyncResp = std::make_shared<bmcweb::AsyncResp>();
    boost::beast::http::fields fields;
    fields.set(boost::beast::http::field::content_disposition,
               R"(form-data; name="UpdateFile"; filename="images/")");

    ctx->onHeadersComplete(ctx, fields, 0);

    // Trailing separator leaves an empty leaf; fall back to the part name
    // rather than rendering '' in the message.
    EXPECT_EQ(ctx->package.name, "UpdateFile");
}

TEST(OnHeadersComplete, UpdateFilePartWithoutFileNameKeepsThePartName)
{
    auto ctx = makeCtx();
    ctx->asyncResp = std::make_shared<bmcweb::AsyncResp>();

    ctx->onHeadersComplete(ctx, makePartFields("UpdateFile"), 0);

    EXPECT_EQ(ctx->package.name, "UpdateFile");
}

TEST(AfterWritePartialData, SatelliteWriteFailureReportsOperationFailed)
{
    auto ctx = makeCtx();
    ctx->asyncResp = std::make_shared<bmcweb::AsyncResp>();
    ctx->state = UpdateCtx::State::WAITING_FOR_UPDATE_FILE_DATA;
    ctx->isLocal = false;

    boost::beast::error_code ec =
        boost::system::errc::make_error_code(boost::system::errc::broken_pipe);
    ctx->afterWritePartialData(ctx, ec, 0);

    // Without a message the response ends with an empty body.
    EXPECT_EQ(ctx->asyncResp->res.resultInt(), 502);
    EXPECT_EQ(ctx->asyncResp->res
                  .jsonValue["error"]["@Message.ExtendedInfo"][0]["MessageId"],
              "Base.1.21.OperationFailed");
}

TEST(AfterWritePartialData, SatelliteWriteFailureKeepsTheSatelliteAnswer)
{
    auto ctx = makeCtx();
    ctx->state = UpdateCtx::State::WAITING_FOR_UPDATE_FILE_DATA;
    ctx->isLocal = false;
    // The satellite rejected the update while the last write was in flight.
    messages::unrecognizedRequestBody(ctx->asyncResp->res);
    ctx->responseReady = true;

    boost::beast::error_code ec =
        boost::system::errc::make_error_code(boost::system::errc::broken_pipe);
    ctx->afterWritePartialData(ctx, ec, 0);

    EXPECT_EQ(ctx->asyncResp->res.resultInt(), 400);
    EXPECT_EQ(ctx->asyncResp->res.jsonValue.dump().find("OperationFailed"),
              std::string::npos);
}

TEST(AfterWritePartialData, SatelliteWriteFailureAfterReleaseDoesNotCrash)
{
    auto ctx = makeCtx();
    ctx->state = UpdateCtx::State::WAITING_FOR_UPDATE_FILE_DATA;
    ctx->isLocal = false;
    // The body was fully parsed and the satellite answered while the last
    // write was in flight, so the response has already been released.
    ctx->parseComplete = true;
    ctx->responseReady = true;
    ctx->releaseClientResponseIfReady();
    ASSERT_FALSE(ctx->asyncResp);

    boost::beast::error_code ec =
        boost::system::errc::make_error_code(boost::system::errc::broken_pipe);
    ctx->afterWritePartialData(ctx, ec, 0);

    EXPECT_EQ(ctx->state, UpdateCtx::State::UPDATE_COMPLETE_ERROR);
}

TEST(AfterWritePartialData, LocalWriteFailureIsNotReportedAsBadGateway)
{
    auto ctx = makeCtx();
    ctx->asyncResp = std::make_shared<bmcweb::AsyncResp>();
    ctx->state = UpdateCtx::State::WAITING_FOR_UPDATE_FILE_DATA;
    ctx->isLocal = true;

    boost::beast::error_code ec =
        boost::system::errc::make_error_code(boost::system::errc::broken_pipe);
    ctx->afterWritePartialData(ctx, ec, 0);

    EXPECT_NE(ctx->asyncResp->res.resultInt(), 502);
}

TEST(HandlePostHeaders, NonMultipartContentTypeNamesTheExpectedValue)
{
    std::error_code ec;
    crow::Request req("", ec);
    req.addHeader(boost::beast::http::field::content_type,
                  "application/octet-stream");
    req.addHeader(boost::beast::http::field::content_length, "1024");
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();

    handleUpdateServiceMultipartUpdatePostHeaders(req, asyncResp);

    EXPECT_EQ(asyncResp->res.resultInt(), 415);
    EXPECT_EQ(asyncResp->res
                  .jsonValue["error"]["@Message.ExtendedInfo"][0]["MessageId"],
              "NvidiaUpdate.1.4.HeaderValueInvalid");
    EXPECT_EQ(asyncResp->res.jsonValue["error"]["@Message.ExtendedInfo"][0]
                                      ["MessageArgs"][2],
              "multipart/form-data");
}

// ---------------------------------------------------------------------------
// Stage 2: inventory lookup and target validation
// ---------------------------------------------------------------------------

std::shared_ptr<boost::asio::local::stream_protocol::socket> makeSocketPtr()
{
    return std::make_shared<boost::asio::local::stream_protocol::socket>(
        getIoContext());
}

task::Payload makePayload()
{
    std::error_code ec;
    crow::Request req("", ec);
    return task::Payload(req);
}

TEST(AfterGetSubtreePaths, InventoryLookupFailureIsRetryable)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    bool failed = false;

    afterGetSubtreePaths(
        asyncResp, makePayload(), makeSocketPtr(), "OnReset", false, {},
        FirmwarePackageInfo{}, false,
        boost::system::errc::make_error_code(boost::system::errc::timed_out),
        {}, []() {}, [&failed]() { failed = true; });

    // The lookup service is restarting; the client can retry rather than
    // being told the service failed internally.
    EXPECT_TRUE(failed);
    EXPECT_EQ(asyncResp->res.resultInt(), 503);
    EXPECT_EQ(errorMessage(asyncResp->res)["MessageId"],
              "Base.1.21.ServiceTemporarilyUnavailable");
}

TEST(AfterGetSubtreePathsSoftware, InventoryLookupFailureIsRetryable)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    bool failed = false;

    afterGetSubtreePathsSoftware(
        asyncResp, makePayload(), makeSocketPtr(), "HGX_FW_GPU_0", "OnReset",
        "nvfw.fwpkg",
        boost::system::errc::make_error_code(boost::system::errc::timed_out),
        {}, []() {}, [&failed]() { failed = true; });

    EXPECT_TRUE(failed);
    EXPECT_EQ(asyncResp->res.resultInt(), 503);
    EXPECT_EQ(errorMessage(asyncResp->res)["MessageId"],
              "Base.1.21.ServiceTemporarilyUnavailable");
}

TEST(AfterGetSubtreePaths, UnknownTargetIsNamedInTheError)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    bool failed = false;
    const std::string target =
        "/redfish/v1/UpdateService/FirmwareInventory/HGX_FW_GPU_0";

    // No inventory path matches, so the target is unknown.
    afterGetSubtreePaths(
        asyncResp, makePayload(), makeSocketPtr(), "OnReset", false, {target},
        FirmwarePackageInfo{}, false, boost::system::error_code{}, {}, []() {},
        [&failed]() { failed = true; });

    EXPECT_TRUE(failed);
    EXPECT_EQ(asyncResp->res.resultInt(), 400);
    EXPECT_EQ(errorMessage(asyncResp->res)["MessageId"],
              "NvidiaUpdate.1.4.FirmwareUpdateTargetInvalid");
    // The operator needs to know which entry was rejected, not just that
    // "Targets" was bad.
    EXPECT_EQ(errorMessage(asyncResp->res)["MessageArgs"][0], target);
}

TEST(AfterGetSubtreePaths, UnparsableTargetDoesNotAbort)
{
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    bool failed = false;
    // Spaces make this unparsable as a relative reference.  The message
    // takes the value as a plain string, so no boost::urls::url_view is
    // built from it; url_view aborts on such input under BOOST_NO_EXCEPTIONS.
    const std::string target = "/redfish/v1/Chassis/HGX Chassis 0";

    afterGetSubtreePaths(
        asyncResp, makePayload(), makeSocketPtr(), "OnReset", false, {target},
        FirmwarePackageInfo{}, false, boost::system::error_code{}, {}, []() {},
        [&failed]() { failed = true; });

    EXPECT_TRUE(failed);
    EXPECT_EQ(asyncResp->res.resultInt(), 400);
    EXPECT_EQ(errorMessage(asyncResp->res)["MessageId"],
              "NvidiaUpdate.1.4.FirmwareUpdateTargetInvalid");
    EXPECT_EQ(errorMessage(asyncResp->res)["MessageArgs"][0], target);
}

// ---------------------------------------------------------------------------
// Stage 4: satellite forwarding
// ---------------------------------------------------------------------------

TEST(SatControllerGetComplete, DiscoveryFailureIsRetryable)
{
    auto ctx = makeCtx();
    ctx->asyncResp = std::make_shared<bmcweb::AsyncResp>();
    ctx->state = UpdateCtx::State::WAITING_FOR_SAT_CONTROLLER_INFO_COMPLETE;

    ctx->satControllerGetComplete(
        ctx, {}, 0,
        boost::system::errc::make_error_code(boost::system::errc::timed_out),
        {});

    EXPECT_EQ(ctx->state, UpdateCtx::State::UPDATE_COMPLETE_ERROR);
    EXPECT_EQ(ctx->asyncResp->res.resultInt(), 503);
    EXPECT_EQ(errorMessage(ctx->asyncResp->res)["MessageId"],
              "Base.1.21.ServiceTemporarilyUnavailable");
}

TEST(SatControllerGetComplete, NoSatelliteConfiguredIsNotFound)
{
    auto ctx = makeCtx();
    ctx->asyncResp = std::make_shared<bmcweb::AsyncResp>();
    ctx->state = UpdateCtx::State::WAITING_FOR_SAT_CONTROLLER_INFO_COMPLETE;
    const std::string target =
        "/redfish/v1/UpdateService/FirmwareInventory/HGX_FW_GPU_0";
    ctx->multiRet.params.targets = std::vector<std::string>{target};

    ctx->satControllerGetComplete(ctx, {target}, 0, boost::system::error_code{},
                                  {});

    // The resource named by the request does not exist on this system.
    EXPECT_EQ(ctx->state, UpdateCtx::State::UPDATE_COMPLETE_ERROR);
    EXPECT_EQ(ctx->asyncResp->res.resultInt(), 404);
    EXPECT_EQ(errorMessage(ctx->asyncResp->res)["MessageId"],
              "Base.1.21.ResourceNotFound");
    EXPECT_EQ(errorMessage(ctx->asyncResp->res)["MessageArgs"][1], target);
}

TEST(SatControllerGetComplete, NoSatelliteConfiguredNamesEveryTarget)
{
    auto ctx = makeCtx();
    ctx->state = UpdateCtx::State::WAITING_FOR_SAT_CONTROLLER_INFO_COMPLETE;
    const std::vector<std::string> targets{
        "/redfish/v1/UpdateService/FirmwareInventory/HGX_FW_GPU_0",
        "/redfish/v1/UpdateService/FirmwareInventory/HGX_FW_GPU_1"};
    ctx->multiRet.params.targets = targets;

    ctx->satControllerGetComplete(ctx, targets, 0, boost::system::error_code{},
                                  {});

    const nlohmann::json& messages =
        ctx->asyncResp->res.jsonValue["error"]["@Message.ExtendedInfo"];
    EXPECT_EQ(ctx->asyncResp->res.resultInt(), 404);
    ASSERT_EQ(messages.size(), 2U);
    EXPECT_EQ(messages[0]["MessageArgs"][1], targets[0]);
    EXPECT_EQ(messages[1]["MessageArgs"][1], targets[1]);
}

TEST(SatControllerGetComplete, NoSatelliteConfiguredNamesTheSatelliteItself)
{
    auto ctx = makeCtx();
    ctx->state = UpdateCtx::State::WAITING_FOR_SAT_CONTROLLER_INFO_COMPLETE;
    const std::string target =
        std::format("/redfish/v1/Chassis/{}", BMCWEB_RFA_HMC_UPDATE_TARGET);
    ctx->multiRet.params.targets = std::vector<std::string>{target};

    // A target naming the satellite itself is dropped from the forwarded
    // list, so the callback receives none.
    ctx->satControllerGetComplete(ctx, {}, 0, boost::system::error_code{}, {});

    EXPECT_EQ(ctx->asyncResp->res.resultInt(), 404);
    EXPECT_EQ(errorMessage(ctx->asyncResp->res)["MessageId"],
              "Base.1.21.ResourceNotFound");
    EXPECT_EQ(errorMessage(ctx->asyncResp->res)["MessageArgs"][0], "Chassis");
    EXPECT_EQ(errorMessage(ctx->asyncResp->res)["MessageArgs"][1], target);
}

TEST(OnHttpClientDataSendComplete, CompleteUploadLivesUntilSatelliteReply)
{
    for (auto status : {boost::beast::http::status::accepted,
                        boost::beast::http::status::bad_request,
                        boost::beast::http::status::bad_gateway})
    {
        auto ctx = makeCtx();
        auto callback = ctx->satelliteResponseCallback(
            std::string(BMCWEB_REDFISH_AGGREGATION_PREFIX),
            boost::urls::url("https://192.168.1.1"));
        std::weak_ptr<UpdateCtx> weak = ctx;
        size_t completionCount = 0;
        std::string expectedLocation;
        if (status != boost::beast::http::status::bad_gateway)
        {
            expectedLocation =
                std::format("/redfish/v1/TaskService/TaskMonitors/{}_42",
                            BMCWEB_REDFISH_AGGREGATION_PREFIX);
        }
        ctx->asyncResp->res.setCompleteRequestHandler([&](crow::Response& res) {
            completionCount++;
            EXPECT_EQ(res.result(), status);
            EXPECT_EQ(res.getHeaderValue("Location"), expectedLocation);
        });
        ctx->state = UpdateCtx::State::UPDATE_COMPLETE;
        // Parsing can finish while the last socket write is still pending.
        ctx->socketInUse = true;
        ctx->onParseComplete(ctx);
        EXPECT_FALSE(ctx->keepAliveUntilSatelliteReply);
        ctx->afterWritePartialData(ctx, {}, 0);
        ctx.reset();

        EXPECT_FALSE(weak.expired());
        EXPECT_EQ(completionCount, 0U);
        crow::Response res;
        res.result(status);
        if (status != boost::beast::http::status::bad_gateway)
        {
            res.addHeader(boost::beast::http::field::location,
                          "/redfish/v1/TaskService/TaskMonitors/42");
        }
        callback(false, 0, res);

        EXPECT_EQ(completionCount, 1U);
        EXPECT_TRUE(weak.expired());
    }
}

TEST(OnHttpClientDataSendComplete, AbortedUploadDoesNotRetainContext)
{
    auto ctx = makeCtx();
    auto callback = ctx->satelliteResponseCallback(
        "satellite", boost::urls::url("https://192.168.1.1"));
    std::weak_ptr<UpdateCtx> weak = ctx;
    ctx->state = UpdateCtx::State::WAITING_FOR_UPDATE_FILE_DATA;
    ctx.reset();

    EXPECT_TRUE(weak.expired());
    crow::Response res;
    res.result(boost::beast::http::status::bad_gateway);
    callback(false, 0, res);
}

TEST(OnHttpClientDataSendComplete, ExtraPartErrorSurvivesLateSatelliteReply)
{
    // Cover a reply both before and after parse completion releases asyncResp.
    for (bool finishParsing : {false, true})
    {
        auto ctx = makeCtx();
        auto callback = ctx->satelliteResponseCallback(
            "satellite", boost::urls::url("https://192.168.1.1"));
        auto asyncResp = ctx->asyncResp;
        ctx->state = UpdateCtx::State::UPDATE_COMPLETE;
        ctx->onHeadersComplete(ctx, makePartFields("ExtraPart"), 0);
        auto expectedError = asyncResp->res.jsonValue;
        if (finishParsing)
        {
            ctx->onParseComplete(ctx);
            EXPECT_FALSE(ctx->asyncResp);
        }

        crow::Response res;
        res.result(boost::beast::http::status::bad_gateway);
        res.addHeader(boost::beast::http::field::location, "/late-task");
        callback(false, 0, res);

        EXPECT_EQ(asyncResp->res.resultInt(), 400);
        EXPECT_EQ(asyncResp->res.jsonValue, expectedError);
        EXPECT_TRUE(asyncResp->res.getHeaderValue("Location").empty());
        EXPECT_FALSE(ctx->keepAliveUntilSatelliteReply);
    }
}

TEST(OnHttpClientDataSendComplete, UnreachableSatelliteNamesTheHost)
{
    auto ctx = makeCtx();
    ctx->asyncResp = std::make_shared<bmcweb::AsyncResp>();
    boost::urls::url host("https://172.31.13.241:8080");

    // The http client reports a connection it never established as 502 with
    // an empty body; without a message the client sees a bare status.
    crow::Response res;
    res.result(boost::beast::http::status::bad_gateway);
    ctx->onHttpClientDataSendComplete(
        ctx, std::string(BMCWEB_REDFISH_AGGREGATION_PREFIX), host, false, 0,
        res);

    EXPECT_EQ(ctx->asyncResp->res.resultInt(), 502);
    EXPECT_EQ(errorMessage(ctx->asyncResp->res)["MessageId"],
              "Base.1.21.CouldNotEstablishConnection");
    EXPECT_EQ(errorMessage(ctx->asyncResp->res)["MessageArgs"][0],
              host.buffer());
}

TEST(OnHttpClientDataSendComplete, SatelliteRejectionIsRelayedUnchanged)
{
    auto ctx = makeCtx();
    ctx->asyncResp = std::make_shared<bmcweb::AsyncResp>();
    boost::urls::url host("https://172.31.13.241:8080");

    // A real answer from the satellite must not be overwritten with a
    // connection error.
    crow::Response res;
    res.result(boost::beast::http::status::bad_request);
    ctx->onHttpClientDataSendComplete(
        ctx, std::string(BMCWEB_REDFISH_AGGREGATION_PREFIX), host, false, 0,
        res);

    EXPECT_EQ(ctx->asyncResp->res.resultInt(), 400);
    EXPECT_EQ(ctx->asyncResp->res.jsonValue.dump().find(
                  "CouldNotEstablishConnection"),
              std::string::npos);
}

// What a satellite answers when it is already running a firmware update
nlohmann::json satelliteUpdateInProgress(std::string_view task)
{
    std::string text =
        std::format("Firmware update task '{}' is already in progress.", task);
    nlohmann::json::object_t message;
    message["MessageId"] = "NvidiaUpdate.1.3.FirmwareUpdateInProgress";
    message["Message"] = text;
    message["MessageArgs"] = nlohmann::json::array({task});
    nlohmann::json::object_t error;
    error["code"] = "NvidiaUpdate.1.3.FirmwareUpdateInProgress";
    error["message"] = text;
    error["@Message.ExtendedInfo"] = nlohmann::json::array({message});
    nlohmann::json body;
    body["error"] = std::move(error);
    return body;
}

TEST(AddPrefixToUpdateInProgressTask, NamesTheSatelliteTaskByItsAggregatedUri)
{
    nlohmann::json body =
        satelliteUpdateInProgress("/redfish/v1/TaskService/Tasks/0");

    addPrefixToUpdateInProgressTask(body, "HGX");

    const nlohmann::json& message = body["error"]["@Message.ExtendedInfo"][0];
    EXPECT_EQ(message["MessageArgs"][0], "/redfish/v1/TaskService/Tasks/HGX_0");
    EXPECT_EQ(
        message["Message"],
        "Firmware update task '/redfish/v1/TaskService/Tasks/HGX_0' is already in progress.");
    EXPECT_EQ(
        body["error"]["message"],
        "Firmware update task '/redfish/v1/TaskService/Tasks/HGX_0' is already in progress.");
}

TEST(AddPrefixToUpdateInProgressTask, KeepsTheTaskCollection)
{
    // Before its task exists the satellite names the collection, which is
    // not a resource of the satellite.
    nlohmann::json body =
        satelliteUpdateInProgress("/redfish/v1/TaskService/Tasks");
    const nlohmann::json expected = body;

    addPrefixToUpdateInProgressTask(body, "HGX");

    EXPECT_EQ(body, expected);
}

TEST(AddPrefixToUpdateInProgressTask, KeepsOtherMessagesAndBodies)
{
    nlohmann::json other =
        satelliteUpdateInProgress("/redfish/v1/TaskService/Tasks/0");
    other["error"]["@Message.ExtendedInfo"][0]["MessageId"] =
        "Base.1.21.ResourceInUse";
    const nlohmann::json expectedOther = other;
    addPrefixToUpdateInProgressTask(other, "HGX");
    EXPECT_EQ(other, expectedOther);

    // A body without an error object, and one that is not an object
    nlohmann::json task;
    task["@odata.id"] = "/redfish/v1/TaskService/Tasks/0";
    const nlohmann::json expectedTask = task;
    addPrefixToUpdateInProgressTask(task, "HGX");
    EXPECT_EQ(task, expectedTask);

    nlohmann::json empty;
    addPrefixToUpdateInProgressTask(empty, "HGX");
    EXPECT_TRUE(empty.is_null());
}

TEST(OnHttpClientDataSendComplete, SatelliteUpdateInProgressNamesAggregatedTask)
{
    auto ctx = makeCtx();
    ctx->asyncResp = std::make_shared<bmcweb::AsyncResp>();
    boost::urls::url host("https://172.31.13.241:8080");

    crow::Response res;
    res.result(boost::beast::http::status::conflict);
    res.addHeader(boost::beast::http::field::content_type, "application/json");
    res.write(
        satelliteUpdateInProgress("/redfish/v1/TaskService/Tasks/3").dump());
    ctx->onHttpClientDataSendComplete(
        ctx, std::string(BMCWEB_REDFISH_AGGREGATION_PREFIX), host, false, 0,
        res);

    EXPECT_EQ(ctx->asyncResp->res.resultInt(), 409);
    EXPECT_EQ(errorMessage(ctx->asyncResp->res)["MessageArgs"][0],
              std::format("/redfish/v1/TaskService/Tasks/{}_3",
                          BMCWEB_REDFISH_AGGREGATION_PREFIX));
}

// ---------------------------------------------------------------------------
// Request intake headers
// ---------------------------------------------------------------------------

TEST(HandlePostHeaders, MissingContentLengthIsReported)
{
    std::error_code ec;
    crow::Request req("", ec);
    req.addHeader(boost::beast::http::field::content_type,
                  "multipart/form-data; boundary=aaa");
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();

    handleUpdateServiceMultipartUpdatePostHeaders(req, asyncResp);

    EXPECT_EQ(asyncResp->res.resultInt(), 400);
    EXPECT_EQ(errorMessage(asyncResp->res)["MessageId"],
              "Base.1.21.HeaderMissing");
}

TEST(HandlePostHeaders, UnparsableContentLengthIsReported)
{
    std::error_code ec;
    crow::Request req("", ec);
    req.addHeader(boost::beast::http::field::content_type,
                  "multipart/form-data; boundary=aaa");
    req.addHeader(boost::beast::http::field::content_length, "not-a-number");
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();

    handleUpdateServiceMultipartUpdatePostHeaders(req, asyncResp);

    EXPECT_EQ(asyncResp->res.resultInt(), 400);
    EXPECT_EQ(errorMessage(asyncResp->res)["MessageId"],
              "Base.1.21.HeaderInvalid");
}

TEST(GetUpdateMessage, MctpDiscoveryCommandFailedRendersFromRegistry)
{
    std::vector<std::string> args{"SetEndpointID", "13",
                                  "no response received before timeout"};

    nlohmann::json msg = getUpdateMessage(
        "NvidiaResourceEvent.1.0.MCTPDiscoveryCommandFailed", args);

    ASSERT_FALSE(msg.empty());
    EXPECT_EQ(msg["MessageId"],
              "NvidiaResourceEvent.1.0.MCTPDiscoveryCommandFailed");
    EXPECT_EQ(
        msg["Message"],
        "MCTP endpoint discovery command 'SetEndpointID' failed for EID '13': no response received before timeout.");
    EXPECT_EQ(msg["MessageArgs"], nlohmann::json(args));
    EXPECT_EQ(msg["MessageSeverity"], "Critical");
    EXPECT_EQ(
        msg["Resolution"],
        "Collect the BMC logs, power-cycle the baseboard, then retry the firmware update. If the issue persists, contact support.");
}

TEST(FirmwareUpdateTaskUri, NamesTheCollectionBeforeAnyUpdateTask)
{
    redfish::fwUpdateTaskIndex.reset();

    EXPECT_EQ(redfish::nvidia::firmwareUpdateTaskUri(),
              "/redfish/v1/TaskService/Tasks");
}

TEST(MalformedUpdateStatusMessage, NamesThePropertyAndTheRecovery)
{
    nlohmann::json::object_t message =
        redfish::nvidia::malformedUpdateStatusMessage("Activation");

    EXPECT_EQ(message["MessageId"], "ResourceEvent.1.3.ResourceErrorsDetected");
    EXPECT_EQ(
        message["Message"],
        "The resource property Activation has detected errors of type 'unexpected D-Bus variant type'.");
    EXPECT_EQ(
        message["MessageArgs"],
        nlohmann::json::array({"Activation", "unexpected D-Bus variant type"}));
    EXPECT_EQ(message["MessageSeverity"], "Critical");
    EXPECT_EQ(
        message["Resolution"],
        "Retry the firmware update. If the malformed status recurs, collect BMC diagnostics and the PLDM Update Agent logs before retrying.");
}

// Tasks install a match and a timer, so these need a bus.
class FirmwareUpdateTaskTest : public ::testing::Test
{
  protected:
    boost::asio::io_context ioc;
    std::unique_ptr<sdbusplus::asio::connection> conn;

    void SetUp() override
    {
        try
        {
            conn = std::make_unique<sdbusplus::asio::connection>(ioc);
        }
        catch (const std::exception& e)
        {
            GTEST_SKIP() << "D-Bus not available: " << e.what();
        }
        crow::connections::systemBus = conn.get();
    }

    void TearDown() override
    {
        task::TaskRegistry::getInstance().getTasks().clear();
        redfish::fwUpdateTaskIndex.reset();
        redfish::fwUpdateInProgress = false;
        crow::connections::systemBus = nullptr;
    }

    static std::shared_ptr<task::TaskData> createTestTask()
    {
        return task::TaskData::createTask(
            [](boost::system::error_code, sdbusplus::message_t&,
               const std::shared_ptr<task::TaskData>&) {
                return !task::completed;
            },
            "");
    }

    // PropertiesChanged as the PLDM Update Agent emits it for an update.
    sdbusplus::message_t propertiesChanged(
        const std::string& iface,
        const dbus::utility::DBusPropertiesMap& values)
    {
        auto msg = conn->new_method_call(
            "xyz.openbmc_project.PLDM", "/xyz/openbmc_project/software/1",
            "org.freedesktop.DBus.Properties", "PropertiesChanged");
        msg.append(iface, values);
        sd_bus_message_seal(msg.get(), 0, 0);
        sd_bus_message_rewind(msg.get(), 1);
        return msg;
    }
};

TEST_F(FirmwareUpdateTaskTest, UriNamesTheRunningTask)
{
    std::shared_ptr<task::TaskData> updateTask = createTestTask();
    redfish::fwUpdateTaskIndex = updateTask->index;

    EXPECT_EQ(redfish::nvidia::firmwareUpdateTaskUri(),
              std::format("/redfish/v1/TaskService/Tasks/{}",
                          updateTask->index));
}

TEST_F(FirmwareUpdateTaskTest, UriNamesTheCollectionOnceTheTaskEnded)
{
    std::shared_ptr<task::TaskData> updateTask = createTestTask();
    redfish::fwUpdateTaskIndex = updateTask->index;

    updateTask->finishTask();

    // The index is left over from an update that is no longer running.
    EXPECT_EQ(redfish::nvidia::firmwareUpdateTaskUri(),
              "/redfish/v1/TaskService/Tasks");
}

TEST_F(FirmwareUpdateTaskTest, UriNamesTheCollectionWhenTheTaskIsGone)
{
    redfish::fwUpdateTaskIndex = createTestTask()->index;

    task::TaskRegistry::getInstance().getTasks().clear();

    EXPECT_EQ(redfish::nvidia::firmwareUpdateTaskUri(),
              "/redfish/v1/TaskService/Tasks");
}

TEST_F(FirmwareUpdateTaskTest, InProgressRejectionNamesTheRunningTask)
{
    std::shared_ptr<task::TaskData> updateTask = createTestTask();
    redfish::fwUpdateTaskIndex = updateTask->index;
    redfish::fwUpdateInProgress = true;
    std::error_code ec;
    crow::Request req("", ec);
    task::Payload payload(req);
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    boost::asio::local::stream_protocol::socket socket(getIoContext());
    auto ctx = std::make_shared<PLDMUpdateCtx>(
        asyncResp, std::move(payload), std::move(socket), "OnReset", false,
        std::vector<sdbusplus::object_path>{}, FirmwarePackageInfo{}, false,
        []() {}, []() {});

    ctx->doUpdate();

    EXPECT_EQ(asyncResp->res.resultInt(), 409);
    EXPECT_EQ(errorMessage(asyncResp->res)["MessageId"],
              "NvidiaUpdate.1.4.FirmwareUpdateInProgress");
    EXPECT_EQ(errorMessage(asyncResp->res)["MessageArgs"][0],
              std::format("/redfish/v1/TaskService/Tasks/{}",
                          updateTask->index));
}

TEST_F(FirmwareUpdateTaskTest, MalformedActivationEndsTheTaskWithItsCause)
{
    std::shared_ptr<task::TaskData> updateTask = createTestTask();
    redfish::fwUpdateInProgress = true;
    redfish::fwUpdateTaskIndex = updateTask->index;
    dbus::utility::DBusPropertiesMap values;
    // Activation is a string enumeration; a number cannot be interpreted.
    values.emplace_back("Activation",
                        dbus::utility::DbusVariantType(uint32_t{1}));
    sdbusplus::message_t msg =
        propertiesChanged("xyz.openbmc_project.Software.Activation", values);

    EXPECT_EQ(redfish::handleCreateTask({}, msg, updateTask), task::completed);

    EXPECT_FALSE(redfish::fwUpdateInProgress);
    ASSERT_EQ(updateTask->messages.size(), 2U);
    EXPECT_EQ(updateTask->messages[0]["MessageId"],
              "ResourceEvent.1.3.ResourceErrorsDetected");
    EXPECT_EQ(updateTask->messages[0]["MessageArgs"][0], "Activation");
    EXPECT_EQ(updateTask->messages[1]["MessageId"],
              "TaskEvent.1.0.TaskAborted");
    // The monitor has stopped, so the task must not be left Running.
    EXPECT_EQ(updateTask->state, "Exception");
    EXPECT_TRUE(updateTask->endTime.has_value());
    EXPECT_EQ(updateTask->status, "Critical");
}

TEST_F(FirmwareUpdateTaskTest, MalformedProgressEndsTheTaskWithItsCause)
{
    std::shared_ptr<task::TaskData> updateTask = createTestTask();
    redfish::fwUpdateInProgress = true;
    redfish::fwUpdateTaskIndex = updateTask->index;
    dbus::utility::DBusPropertiesMap values;
    // Progress is a byte; a string cannot be interpreted.
    values.emplace_back("Progress",
                        dbus::utility::DbusVariantType(std::string("50")));
    sdbusplus::message_t msg = propertiesChanged(
        "xyz.openbmc_project.Software.ActivationProgress", values);

    EXPECT_EQ(redfish::handleCreateTask({}, msg, updateTask), task::completed);

    // Nothing else releases the guard once the monitor has stopped; a
    // guard left set rejects every later update until bmcweb restarts.
    EXPECT_FALSE(redfish::fwUpdateInProgress);
    ASSERT_EQ(updateTask->messages.size(), 2U);
    EXPECT_EQ(updateTask->messages[0]["MessageId"],
              "ResourceEvent.1.3.ResourceErrorsDetected");
    EXPECT_EQ(updateTask->messages[0]["MessageArgs"][0], "Progress");
    EXPECT_EQ(updateTask->messages[1]["MessageId"],
              "TaskEvent.1.0.TaskAborted");
    EXPECT_EQ(updateTask->state, "Exception");
    EXPECT_TRUE(updateTask->endTime.has_value());
}

TEST_F(FirmwareUpdateTaskTest, ClaimingTheGuardForgetsTheEarlierTask)
{
    std::shared_ptr<task::TaskData> earlierTask = createTestTask();
    redfish::fwUpdateTaskIndex = earlierTask->index;

    redfish::nvidia::claimFirmwareUpdateGuard();

    EXPECT_TRUE(redfish::fwUpdateInProgress);
    EXPECT_FALSE(redfish::fwUpdateTaskIndex.has_value());
    // The new update has no task yet, so the collection is named
    EXPECT_EQ(redfish::nvidia::firmwareUpdateTaskUri(),
              "/redfish/v1/TaskService/Tasks");
}

TEST_F(FirmwareUpdateTaskTest, MalformedStatusOfAnEarlierTaskKeepsTheGuard)
{
    // The task of an earlier update is still monitored when a new request
    // claims the guard; its malformed signal must not unlock the new update.
    std::shared_ptr<task::TaskData> earlierTask = createTestTask();
    redfish::fwUpdateTaskIndex = earlierTask->index;
    redfish::nvidia::claimFirmwareUpdateGuard();
    dbus::utility::DBusPropertiesMap values;
    values.emplace_back("Progress",
                        dbus::utility::DbusVariantType(std::string("50")));
    sdbusplus::message_t msg = propertiesChanged(
        "xyz.openbmc_project.Software.ActivationProgress", values);

    EXPECT_EQ(redfish::handleCreateTask({}, msg, earlierTask), task::completed);

    EXPECT_TRUE(redfish::fwUpdateInProgress);
    EXPECT_EQ(earlierTask->state, "Exception");
}

} // namespace
} // namespace redfish::nvidia
// Nvidia code ends here
