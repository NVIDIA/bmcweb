// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright OpenBMC Authors
#include "bmcweb_config.h"

#include "async_resp.hpp"
#include "authentication.hpp"
#include "dbus_privileges.hpp"
#include "dbus_utility.hpp"
#include "http/http2_connection.hpp"
#include "http/http_body_limits.hpp"
#include "http/http_connection.hpp"
#include "http/http_request.hpp"
#include "http/http_response.hpp"
#include "http_connect_types.hpp"
#include "multipart_parser.hpp"
#include "nvidia_persistent_data.hpp"
#include "routing/baserule.hpp"
#include "sessions.hpp"
#include "test_stream.hpp"

#include <nghttp2/nghttp2.h>

#include <boost/asio/buffer.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address_v4.hpp>
#include <boost/asio/ssl/context.hpp>
#include <boost/asio/ssl/stream.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/write.hpp>
#include <boost/beast/_experimental/test/stream.hpp>
#include <boost/beast/http/field.hpp>
#include <boost/beast/http/status.hpp>
#include <boost/beast/http/verb.hpp>
#include <nlohmann/json.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "gtest/gtest.h"
namespace crow
{

struct FakeHandler
{
    template <typename Adaptor>
    static void handleUpgrade(
        const std::shared_ptr<Request>& /*req*/,
        const std::shared_ptr<bmcweb::AsyncResp>& /*asyncResp*/,
        Adaptor&& /*adaptor*/)
    {
        // Handle Upgrade should never be called
        EXPECT_FALSE(true);
    }

    // Nvidia code starts here
    void handleHeaders(const std::shared_ptr<Request>& /*req*/,
                       const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
                       std::move_only_function<void()> headersCompleteCallback)
    {
        handleHeadersCalled = true;
        if (rejectHeaders)
        {
            asyncResp->res.result(boost::beast::http::status::bad_request);
            asyncResp->res.write("HeadersRejectedResponse");
        }
        headersCompleteCallback();
    }

    // Nvidia code ends here
    void handle(const std::shared_ptr<Request>& req,
                const std::shared_ptr<bmcweb::AsyncResp>& /*asyncResp*/)
    {
        EXPECT_EQ(req->method(), boost::beast::http::verb::get);
        EXPECT_EQ(req->target(), "/");
        EXPECT_EQ(req->getHeaderValue(boost::beast::http::field::host),
                  "openbmc_project.xyz");
        EXPECT_FALSE(req->keepAlive());
        EXPECT_EQ(req->version(), 11);
        EXPECT_EQ(req->body(), "Hello, World!");

        called = true;
    }

    bool handleAuthFailed(const std::shared_ptr<Request>& req,
                          const std::shared_ptr<bmcweb::AsyncResp>& asyncResp)
    {
        authFailedTarget = req->target();
        asyncResp->res.result(boost::beast::http::status::unauthorized);
        asyncResp->res.addHeader(boost::beast::http::field::www_authenticate,
                                 "Basic");
        asyncResp->res.write("AuthFailedResponseString");
        authFailedCalled = true;
        return true;
    }

    bool called = false;
    bool authFailedCalled = false;
    // Nvidia code starts here
    bool handleHeadersCalled = false;
    bool rejectHeaders = false;
    std::string authFailedTarget;
    // Nvidia code ends here
};

struct ClockFake
{
    bool wascalled = false;
    std::string getDateStr()
    {
        wascalled = true;
        return "TestTime";
    }
};

struct QueryLimitHandler : FakeHandler
{
    void handle(const std::shared_ptr<Request>& /*req*/,
                const std::shared_ptr<bmcweb::AsyncResp>& /*asyncResp*/)
    {
        called = true;
    }
};

static void checkQueryLengthResponse(const std::string& encodedValue,
                                    bool allowed, bool expectContinue)
{
    boost::asio::io_context io;
    ClockFake clock;
    TestStream stream(io);
    TestStream out(io);
    stream.connect(out);
    std::string request = "GET /redfish/v1?$filter=" + encodedValue +
                          " HTTP/1.1\r\nHost: openbmc_project.xyz\r\n";
    if (expectContinue)
    {
        // Deliberately leave the body unread: rejection must not wait for it.
        request += "Expect: 100-continue\r\nContent-Length: 1\r\n";
    }
    request += "\r\n";
    out.write_some(boost::asio::buffer(request));
    QueryLimitHandler handler;
    boost::asio::steady_timer timer(io);
    std::function<std::string()> date(
        std::bind_front(&ClockFake::getDateStr, &clock));
    boost::asio::ssl::context context{boost::asio::ssl::context::tls};
    auto conn = std::make_shared<Connection<TestStream, QueryLimitHandler>>(
        &handler, HttpType::HTTP, std::move(timer), date,
        boost::asio::ssl::stream<TestStream>(std::move(stream), context));
    conn->disableAuth();
    conn->start();
    io.poll();

    std::string response(out.str());
    EXPECT_EQ(handler.called, allowed);
    EXPECT_EQ(handler.handleHeadersCalled, allowed);
    ASSERT_TRUE(response.starts_with(allowed ? "HTTP/1.1 200 OK\r\n"
                                             : "HTTP/1.1 400 Bad Request\r\n"));
    EXPECT_NE(response.find("Content-Length: 0\r\n"), std::string::npos);
    EXPECT_TRUE(response.ends_with("\r\n\r\n"));
    EXPECT_EQ(response.find(encodedValue), std::string::npos);
    EXPECT_EQ(response.find("100 Continue"), std::string::npos);
    if (!allowed)
    {
        EXPECT_NE(response.find("Connection: close\r\n"), std::string::npos);
    }
}

TEST(http_connection, QueryValueAtDecodedLimitReachesHandler)
{
    checkQueryLengthResponse(std::string(256, 'a'), true, false);
    std::string encoded;
    for (size_t i = 0; i < 256; ++i)
    {
        encoded += "%61";
    }
    checkQueryLengthResponse(encoded, true, false);
}

TEST(http_connection, OversizedQueryValueReturnsEmpty400BeforeHandler)
{
    checkQueryLengthResponse(std::string(257, 'a'), false, false);
    checkQueryLengthResponse(std::string(1000, 'a'), false, false);
    checkQueryLengthResponse(std::string(257, 'a'), false, true);
    std::string encoded;
    for (size_t i = 0; i < 257; ++i)
    {
        encoded += "%61";
    }
    checkQueryLengthResponse(encoded, false, false);
}

TEST(http_connection, RequestPropogates)
{
    boost::asio::io_context io;
    ClockFake clock;
    TestStream stream(io);
    TestStream out(io);
    stream.connect(out);

    out.write_some(boost::asio::buffer(
        "GET / HTTP/1.1\r\n"
        "Host: openbmc_project.xyz\r\n"
        "Connection: close\r\n"
        "Content-Length: 13\r\n\r\n"
        "Hello, World!"));
    FakeHandler handler;
    boost::asio::steady_timer timer(io);
    std::function<std::string()> date(
        std::bind_front(&ClockFake::getDateStr, &clock));

    boost::asio::ssl::context context{boost::asio::ssl::context::tls};
    std::shared_ptr<Connection<TestStream, FakeHandler>> conn =
        std::make_shared<Connection<TestStream, FakeHandler>>(
            &handler, HttpType::HTTP, std::move(timer), date,
            boost::asio::ssl::stream<TestStream>(std::move(stream), context));
    conn->disableAuth();
    conn->start();

    std::string expected =
        "HTTP/1.1 200 OK\r\n"
        "Connection: close\r\n"
        "Strict-Transport-Security: max-age=31536000; includeSubdomains\r\n"
        "Pragma: no-cache\r\n"
        "Cache-Control: no-store, max-age=0\r\n"
        "X-Content-Type-Options: nosniff\r\n"
        "Date: TestTime\r\n"
        "Content-Length: 0\r\n\r\n";
    const size_t expectedTotal = expected.size();

    std::string outStr;
    while (outStr.size() < expectedTotal)
    {
        io.run_one();
        outStr = out.str();
    }
    EXPECT_TRUE(handler.called);
    // Nvidia code starts here
    EXPECT_TRUE(handler.handleHeadersCalled);
    // Nvidia code ends here
    EXPECT_EQ(outStr, expected);
    EXPECT_TRUE(clock.wascalled);
}

struct FileHandler
{
    template <typename Adaptor>
    static void handleUpgrade(
        const std::shared_ptr<Request>& /*req*/,
        const std::shared_ptr<bmcweb::AsyncResp>& /*asyncResp*/,
        Adaptor&& /*adaptor*/)
    {
        EXPECT_FALSE(true);
    }

    static void handleHeaders(
        const std::shared_ptr<Request>& /*req*/,
        const std::shared_ptr<bmcweb::AsyncResp>& /*asyncResp*/,
        std::move_only_function<void()> headersCompleteCallback)
    {
        headersCompleteCallback();
    }

    void handle(const std::shared_ptr<Request>& /*req*/,
                const std::shared_ptr<bmcweb::AsyncResp>& asyncResp) const
    {
        EXPECT_EQ(asyncResp->res.openFile(path), crow::OpenCode::Success);
    }

    static bool handleAuthFailed(
        const std::shared_ptr<Request>& /*req*/,
        const std::shared_ptr<bmcweb::AsyncResp>& /*asyncResp*/)
    {
        return false;
    }

    std::filesystem::path path;
};

TEST(http_connection, FileResponseToKeepAliveClientSendsConnectionClose)
{
    std::filesystem::path path =
        std::filesystem::temp_directory_path() / "bmcweb_file_response_test";
    {
        std::ofstream file(path);
        file << "file body";
    }

    boost::asio::io_context io;
    ClockFake clock;
    TestStream stream(io);
    TestStream out(io);
    stream.connect(out);

    out.write_some(boost::asio::buffer("GET / HTTP/1.1\r\n"
                                       "Host: openbmc_project.xyz\r\n"
                                       "Connection: keep-alive\r\n\r\n"));
    FileHandler handler;
    handler.path = path;
    boost::asio::steady_timer timer(io);
    std::function<std::string()> date(
        std::bind_front(&ClockFake::getDateStr, &clock));

    boost::asio::ssl::context context{boost::asio::ssl::context::tls};
    std::shared_ptr<Connection<TestStream, FileHandler>> conn =
        std::make_shared<Connection<TestStream, FileHandler>>(
            &handler, HttpType::HTTP, std::move(timer), date,
            boost::asio::ssl::stream<TestStream>(std::move(stream), context));
    conn->disableAuth();
    conn->start();

    // Streamed responses close the socket after the body, so the client must
    // be told not to reuse the connection.
    std::string outStr;
    bool sawBody = false;
    for (size_t operation = 0; operation < 1000; operation++)
    {
        if (io.run_one() == 0)
        {
            break;
        }
        outStr = out.str();
        if (outStr.find("file body") != std::string::npos)
        {
            sawBody = true;
            break;
        }
    }
    std::filesystem::remove(path);
    ASSERT_TRUE(sawBody) << outStr;
    EXPECT_NE(outStr.find("Connection: close\r\n"), std::string::npos)
        << outStr;
    EXPECT_EQ(outStr.find("Connection: keep-alive"), std::string::npos)
        << outStr;
}

TEST(http_connection, AuthFailedCallsHandler)
{
    boost::asio::io_context io;
    ClockFake clock;
    TestStream stream(io);
    TestStream out(io);
    stream.connect(out);

    out.write_some(boost::asio::buffer("GET /redfish/v1/Systems HTTP/1.1\r\n"
                                       "Host: openbmc_project.xyz\r\n"
                                       "Connection: close\r\n\r\n"));

    FakeHandler handler;
    boost::asio::steady_timer timer(io);
    std::function<std::string()> date(
        std::bind_front(&ClockFake::getDateStr, &clock));

    boost::asio::ssl::context context{boost::asio::ssl::context::tls};
    std::shared_ptr<crow::Connection<TestStream, FakeHandler>> conn =
        std::make_shared<crow::Connection<TestStream, FakeHandler>>(
            &handler, HttpType::HTTP, std::move(timer), date,
            boost::asio::ssl::stream<TestStream>(std::move(stream), context));
    conn->start();

    std::string expected =
        "HTTP/1.1 401 Unauthorized\r\n"
        "WWW-Authenticate: Basic\r\n"
        "Connection: close\r\n"
        "Strict-Transport-Security: max-age=31536000; includeSubdomains\r\n"
        "Pragma: no-cache\r\n"
        "Cache-Control: no-store, max-age=0\r\n"
        "X-Content-Type-Options: nosniff\r\n"
        "Date: TestTime\r\n"
        "Content-Length: 24\r\n\r\n"
        "AuthFailedResponseString";
    const size_t expectedTotal = expected.size();

    std::string outStr;
    while (outStr.size() < expectedTotal)
    {
        io.run_one();
        outStr = out.str();
    }
    EXPECT_TRUE(handler.authFailedCalled);
    EXPECT_FALSE(handler.handleHeadersCalled);
    EXPECT_EQ(handler.authFailedTarget, "/redfish/v1/Systems");
    EXPECT_EQ(outStr, expected);
    EXPECT_TRUE(clock.wascalled);
}

TEST(http_connection, AuthFailedBeforeStreamingRequestHandler)
{
    boost::asio::io_context io;
    ClockFake clock;
    TestStream stream(io);
    TestStream out(io);
    stream.connect(out);

    out.write_some(boost::asio::buffer(
        "POST /redfish/v1/UpdateService/update-multipart/ HTTP/1.1\r\n"
        "Host: openbmc_project.xyz\r\n"
        "Connection: close\r\n"
        "Content-Type: multipart/form-data; boundary=x\r\n"
        "Content-Length: 1\r\n\r\n"
        "x"));

    FakeHandler handler;
    boost::asio::steady_timer timer(io);
    std::function<std::string()> date(
        std::bind_front(&ClockFake::getDateStr, &clock));

    boost::asio::ssl::context context{boost::asio::ssl::context::tls};
    std::shared_ptr<crow::Connection<TestStream, FakeHandler>> conn =
        std::make_shared<crow::Connection<TestStream, FakeHandler>>(
            &handler, HttpType::HTTP, std::move(timer), date,
            boost::asio::ssl::stream<TestStream>(std::move(stream), context));
    conn->start();

    std::string expected =
        "HTTP/1.1 401 Unauthorized\r\n"
        "WWW-Authenticate: Basic\r\n"
        "Connection: close\r\n"
        "Strict-Transport-Security: max-age=31536000; includeSubdomains\r\n"
        "Pragma: no-cache\r\n"
        "Cache-Control: no-store, max-age=0\r\n"
        "X-Content-Type-Options: nosniff\r\n"
        "Date: TestTime\r\n"
        "Content-Length: 24\r\n\r\n"
        "AuthFailedResponseString";
    const size_t expectedTotal = expected.size();

    std::string outStr;
    while (outStr.size() < expectedTotal)
    {
        io.run_one();
        outStr = out.str();
    }
    EXPECT_TRUE(handler.authFailedCalled);
    EXPECT_FALSE(handler.handleHeadersCalled);
    EXPECT_EQ(handler.authFailedTarget,
              "/redfish/v1/UpdateService/update-multipart/");
    EXPECT_EQ(outStr, expected);
    EXPECT_TRUE(clock.wascalled);
}

TEST(http_connection, RejectedHeadersReturnResponseBeforeBodyRead)
{
    boost::asio::io_context io;
    ClockFake clock;
    TestStream stream(io);
    TestStream out(io);
    stream.connect(out);

    out.write_some(boost::asio::buffer(
        "POST /redfish/v1/UpdateService/update-multipart/ HTTP/1.1\r\n"
        "Host: openbmc_project.xyz\r\n"
        "Connection: keep-alive\r\n"
        "Content-Type: multipart/form-data; boundary=x\r\n"
        "Transfer-Encoding: chunked\r\n"
        "Expect: 100-continue\r\n\r\n"
        "1\r\nx\r\n0\r\n\r\n"));

    FakeHandler handler;
    handler.rejectHeaders = true;
    boost::asio::steady_timer timer(io);
    std::function<std::string()> date(
        std::bind_front(&ClockFake::getDateStr, &clock));

    boost::asio::ssl::context context{boost::asio::ssl::context::tls};
    std::shared_ptr<crow::Connection<TestStream, FakeHandler>> conn =
        std::make_shared<crow::Connection<TestStream, FakeHandler>>(
            &handler, HttpType::HTTP, std::move(timer), date,
            boost::asio::ssl::stream<TestStream>(std::move(stream), context));
    conn->disableAuth();
    conn->start();

    std::string expected =
        "HTTP/1.1 400 Bad Request\r\n"
        "Connection: close\r\n"
        "Strict-Transport-Security: max-age=31536000; includeSubdomains\r\n"
        "Pragma: no-cache\r\n"
        "Cache-Control: no-store, max-age=0\r\n"
        "X-Content-Type-Options: nosniff\r\n"
        "Date: TestTime\r\n"
        "Content-Length: 23\r\n\r\n"
        "HeadersRejectedResponse";
    const size_t expectedTotal = expected.size();

    std::string outStr;
    for (size_t operation = 0; operation < 20 && outStr.size() < expectedTotal;
         operation++)
    {
        if (io.run_one() == 0)
        {
            break;
        }
        outStr = out.str();
    }
    EXPECT_FALSE(handler.called);
    EXPECT_TRUE(handler.handleHeadersCalled);
    EXPECT_EQ(outStr, expected);
    EXPECT_TRUE(clock.wascalled);
}

namespace
{

struct Http2RejectedStreamHandler
{
    void rejectStream(const std::shared_ptr<Request>& req,
                      const std::shared_ptr<bmcweb::AsyncResp>& asyncResp)
    {
        req->streamInputRoute = true;

        MultipartParserStreamingCallbacks callbacks;
        callbacks.onDataAvailable = [this](std::string_view /*data*/) {
            bodyDispatchCount++;
        };
        callbacks.onParseComplete = [this]() { updateStartCount++; };
        req->req.body().setMultipartParserCallbacks(std::move(callbacks));

        asyncResp->res.result(boost::beast::http::status::forbidden);
        asyncResp->res.write("HeadersRejectedResponse");
    }

    void handleHeaders(const std::shared_ptr<Request>& req,
                       const std::shared_ptr<bmcweb::AsyncResp>& asyncResp,
                       std::move_only_function<void()> onValidationDone)
    {
        headersCalled++;
        rejectStream(req, asyncResp);
        onValidationDone();
    }

    bool handleAuthFailed(const std::shared_ptr<Request>& req,
                          const std::shared_ptr<bmcweb::AsyncResp>& asyncResp)
    {
        authFailedCalled++;
        rejectStream(req, asyncResp);
        return true;
    }

    void handle(const std::shared_ptr<Request>& /*req*/,
                const std::shared_ptr<bmcweb::AsyncResp>& /*asyncResp*/)
    {
        updateStartCount++;
    }

    size_t headersCalled = 0;
    size_t authFailedCalled = 0;
    size_t bodyDispatchCount = 0;
    size_t updateStartCount = 0;
};

void appendHttp2Frame(std::string& output, uint8_t type, uint8_t flags,
                      uint32_t streamId, std::string_view payload)
{
    const uint32_t length = static_cast<uint32_t>(payload.size());
    output.push_back(static_cast<char>((length >> 16U) & 0xffU));
    output.push_back(static_cast<char>((length >> 8U) & 0xffU));
    output.push_back(static_cast<char>(length & 0xffU));
    output.push_back(static_cast<char>(type));
    output.push_back(static_cast<char>(flags));
    output.push_back(static_cast<char>((streamId >> 24U) & 0x7fU));
    output.push_back(static_cast<char>((streamId >> 16U) & 0xffU));
    output.push_back(static_cast<char>((streamId >> 8U) & 0xffU));
    output.push_back(static_cast<char>(streamId & 0xffU));
    output.append(payload);
}

std::string makeHttp2StreamingRequest(
    std::string_view path, uint32_t streamId = 1, bool includePreface = true)
{
    std::string request;
    if (includePreface)
    {
        request = "PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n";
        appendHttp2Frame(request, NGHTTP2_SETTINGS, NGHTTP2_FLAG_NONE, 0, {});
    }

    std::string headers;
    headers.push_back(static_cast<char>(0x83)); // :method POST
    headers.push_back(static_cast<char>(0x87)); // :scheme https
    headers.push_back(static_cast<char>(0x01)); // :authority, literal
    constexpr std::string_view authority = "localhost";
    headers.push_back(static_cast<char>(authority.size()));
    headers.append(authority);
    headers.push_back(static_cast<char>(0x04)); // :path, literal
    headers.push_back(static_cast<char>(path.size()));
    headers.append(path);
    appendHttp2Frame(request, NGHTTP2_HEADERS, NGHTTP2_FLAG_END_HEADERS,
                     streamId, headers);
    appendHttp2Frame(request, NGHTTP2_DATA, NGHTTP2_FLAG_END_STREAM, streamId,
                     "multipart-body");
    return request;
}

struct Http2AcceptStreamHandler
{
    static void handleHeaders(
        const std::shared_ptr<Request>& /*req*/,
        const std::shared_ptr<bmcweb::AsyncResp>& /*asyncResp*/,
        std::move_only_function<void()> onValidationDone)
    {
        onValidationDone();
    }

    static bool handleAuthFailed(
        const std::shared_ptr<Request>& /*req*/,
        const std::shared_ptr<bmcweb::AsyncResp>& /*asyncResp*/)
    {
        return false;
    }

    void handle(const std::shared_ptr<Request>& /*req*/,
                const std::shared_ptr<bmcweb::AsyncResp>& /*asyncResp*/)
    {
        handleCount++;
    }

    size_t handleCount = 0;
};

class MtlsTestRule : public BaseRule
{
  public:
    MtlsTestRule() : BaseRule("/mtls-test") {}
    void validate() override {}
    void handle(Request& /*req*/,
                const std::shared_ptr<bmcweb::AsyncResp>& /*asyncResp*/,
                const std::vector<std::string>& /*params*/) override
    {}
};

struct Http2MtlsHandler : Http2AcceptStreamHandler
{
    void handle(const std::shared_ptr<Request>& req,
                const std::shared_ptr<bmcweb::AsyncResp>& asyncResp)
    {
        ASSERT_NE(req->mtlsGuard, nullptr);
        ASSERT_NE(req->session, nullptr);
        EXPECT_EQ(req->session, req->mtlsGuard->session());
        if (authentication::isOnAllowlist(req->url().path(), req->method()))
        {
            handleCount++;
            return;
        }
        // Normal routes validate privileges after their body is received.
        // Hold both streams at the GetUserInfo callback boundary, as if
        // their D-Bus replies have not arrived yet.
        validations.emplace_back([req, asyncResp, this]() {
            dbus::utility::DBusPropertiesMap userInfo = {
                {"UserPrivilege", std::string("priv-admin")},
                {"RemoteUser", false},
                {"UserPasswordExpired", false},
                {"UserGroups", std::vector<std::string>{"redfish"}},
                {"UserEnabled", true},
                {"UserLockedForFailedAttempt", false}};
            EXPECT_TRUE(
                afterGetUserInfoValidate(*req, asyncResp, rule, userInfo));
            EXPECT_EQ(req->session, req->mtlsGuard->session());
            handleCount++;
        });
    }

    void resolveUserInfo()
    {
        auto callbacks = std::move(validations);
        for (auto& callback : callbacks)
        {
            callback();
        }
    }

    MtlsTestRule rule;
    std::vector<std::move_only_function<void()>> validations;
};

class Http2MtlsConnection : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        if constexpr (!BMCWEB_MUTUAL_TLS_AUTH)
        {
            GTEST_SKIP() << "Requires mutual-tls-auth=enabled";
        }
        savedAuth = store.getAuthMethodsConfig();
        savedTls = persistent_data::nvidia::getConfig().isTLSAuthEnabled();
        store.getAuthMethodsConfig().tls = true;
        persistent_data::nvidia::getConfig().fromJson(
            {{"tls_auth_enabled", true}});
        before = store.getAllUniqueIds().size();
        refsBefore = store.mtlsRefCounts.size();
    }

    void TearDown() override
    {
        if constexpr (!BMCWEB_MUTUAL_TLS_AUTH)
        {
            return;
        }
        store.getAuthMethodsConfig() = savedAuth;
        persistent_data::nvidia::getConfig().fromJson(
            {{"tls_auth_enabled", savedTls}});
    }

    using MtlsConnection = HTTP2Connection<TestStream, Http2MtlsHandler>;
    persistent_data::SessionStore& store =
        persistent_data::SessionStore::getInstance();
    persistent_data::AuthConfigMethods savedAuth;
    bool savedTls = false;
    size_t before = 0;
    size_t refsBefore = 0;
    boost::asio::io_context io;
    boost::asio::ssl::context sslCtx{boost::asio::ssl::context::tls_server};
    std::function<std::string()> date = []() { return "TestTime"; };

    std::shared_ptr<MtlsConnection> connect(Http2MtlsHandler& handler,
                                            TestStream& client)
    {
        TestStream server(io);
        server.connect(client);
        auto guard = persistent_data::SessionStore::createMtlsGuard(
            "user", boost::asio::ip::address_v4::loopback());
        auto conn = std::make_shared<MtlsConnection>(
            boost::asio::ssl::stream<TestStream>(std::move(server), sslCtx),
            &handler, date, HttpType::HTTP, std::move(guard),
            boost::asio::ip::address_v4::loopback());
        conn->start();
        return conn;
    }

    void send(TestStream& client, std::string_view path, uint32_t streamId = 1)
    {
        auto request = makeHttp2StreamingRequest(path, streamId, streamId == 1);
        boost::asio::write(client, boost::asio::buffer(request));
        io.restart();
        io.poll();
    }

    void close(std::shared_ptr<MtlsConnection>& conn)
    {
        conn->close();
        conn.reset();
        io.restart();
        io.poll();
    }
};

TEST_F(Http2MtlsConnection, ConcurrentStreamsShareUntilLastConnectionCloses)
{
    Http2MtlsHandler handlerA;
    Http2MtlsHandler handlerB;
    TestStream clientA(io);
    TestStream clientB(io);
    auto connA = connect(handlerA, clientA);
    auto connB = connect(handlerB, clientB);
    constexpr std::string_view path = "/redfish/v1/Systems/system";
    send(clientA, path);
    send(clientA, path, 3);
    send(clientB, path);
    ASSERT_EQ(handlerA.validations.size(), 2U);
    ASSERT_EQ(handlerB.validations.size(), 1U);
    EXPECT_EQ(store.getAllUniqueIds().size(), before);
    EXPECT_EQ(store.mtlsRefCounts.size(), refsBefore);

    handlerA.resolveUserInfo();
    handlerB.resolveUserInfo();
    io.restart();
    io.poll();
    EXPECT_EQ(handlerA.handleCount, 2U);
    EXPECT_EQ(handlerB.handleCount, 1U);
    EXPECT_EQ(store.getAllUniqueIds().size(), before + 1);
    ASSERT_EQ(store.mtlsRefCounts.size(), refsBefore + 1);
    // Two connections, not three streams, own the listed session.
    for (const auto& [token, count] : store.mtlsRefCounts)
    {
        EXPECT_EQ(count, 2U);
    }

    close(connA);
    EXPECT_EQ(store.getAllUniqueIds().size(), before + 1);
    close(connB);
    EXPECT_EQ(store.getAllUniqueIds().size(), before);
    EXPECT_EQ(store.mtlsRefCounts.size(), refsBefore);
}

TEST_F(Http2MtlsConnection, AllowlistedRequestsNeverRegisterSession)
{
    Http2MtlsHandler handler;
    TestStream client(io);
    auto conn = connect(handler, client);
    send(client, "/redfish/v1/SessionService/Sessions");
    EXPECT_TRUE(handler.validations.empty());
    EXPECT_EQ(handler.handleCount, 1U);
    EXPECT_EQ(store.getAllUniqueIds().size(), before);
    EXPECT_EQ(store.mtlsRefCounts.size(), refsBefore);
    close(conn);
    EXPECT_EQ(store.getAllUniqueIds().size(), before);
}

// POST with no Content-Length and a DATA frame of bodySize bytes that does
// not set END_STREAM, like a pre-auth client streaming an endless body.
std::string makeHttp2UnboundedBodyRequest(std::string_view path,
                                          size_t bodySize)
{
    std::string request = "PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n";
    appendHttp2Frame(request, NGHTTP2_SETTINGS, NGHTTP2_FLAG_NONE, 0, {});

    std::string headers;
    headers.push_back(static_cast<char>(0x83)); // :method POST
    headers.push_back(static_cast<char>(0x87)); // :scheme https
    headers.push_back(static_cast<char>(0x01)); // :authority, literal
    constexpr std::string_view authority = "localhost";
    headers.push_back(static_cast<char>(authority.size()));
    headers.append(authority);
    headers.push_back(static_cast<char>(0x04)); // :path, literal
    headers.push_back(static_cast<char>(path.size()));
    headers.append(path);
    appendHttp2Frame(request, NGHTTP2_HEADERS, NGHTTP2_FLAG_END_HEADERS, 1,
                     headers);
    appendHttp2Frame(request, NGHTTP2_DATA, NGHTTP2_FLAG_NONE, 1,
                     std::string(bodySize, 'A'));
    return request;
}

struct Http2ResponseFrames
{
    size_t headers = 0;
    size_t final = 0;
    size_t rstStreams = 0;
    std::string body;
};

uint32_t readHttp2Uint24(std::string_view input)
{
    return (static_cast<uint32_t>(static_cast<uint8_t>(input[0])) << 16U) |
           (static_cast<uint32_t>(static_cast<uint8_t>(input[1])) << 8U) |
           static_cast<uint32_t>(static_cast<uint8_t>(input[2]));
}

uint32_t readHttp2StreamId(std::string_view input)
{
    return (static_cast<uint32_t>(static_cast<uint8_t>(input[0]) & 0x7fU)
            << 24U) |
           (static_cast<uint32_t>(static_cast<uint8_t>(input[1])) << 16U) |
           (static_cast<uint32_t>(static_cast<uint8_t>(input[2])) << 8U) |
           static_cast<uint32_t>(static_cast<uint8_t>(input[3]));
}

Http2ResponseFrames parseHttp2ResponseFrames(std::string_view wireData,
                                             uint32_t expectedStreamId = 1)
{
    Http2ResponseFrames response;
    constexpr size_t frameHeaderSize = 9;
    while (wireData.size() >= frameHeaderSize)
    {
        const uint32_t length = readHttp2Uint24(wireData);
        if (wireData.size() < frameHeaderSize + length)
        {
            break;
        }
        const uint8_t type = static_cast<uint8_t>(wireData[3]);
        const uint8_t flags = static_cast<uint8_t>(wireData[4]);
        const uint32_t streamId = readHttp2StreamId(wireData.substr(5, 4));
        const std::string_view payload =
            wireData.substr(frameHeaderSize, length);
        if (streamId == expectedStreamId)
        {
            if (type == NGHTTP2_HEADERS)
            {
                response.headers++;
            }
            if (type == NGHTTP2_DATA)
            {
                response.body.append(payload);
            }
            if (type == NGHTTP2_RST_STREAM)
            {
                response.rstStreams++;
            }
            if ((flags & NGHTTP2_FLAG_END_STREAM) != 0)
            {
                response.final++;
            }
        }
        wireData.remove_prefix(frameHeaderSize + length);
    }
    return response;
}

TEST(Http2Connection, RejectedStreamingHeadersSendOneResponse)
{
    boost::asio::io_context io;
    TestStream stream(io);
    TestStream output(io);
    stream.connect(output);

    const std::string request =
        makeHttp2StreamingRequest("/redfish/v1/SessionService/Sessions");
    boost::asio::write(output, boost::asio::buffer(request));

    Http2RejectedStreamHandler handler;
    std::function<std::string()> date([]() { return "TestTime"; });
    boost::asio::ssl::context sslCtx(boost::asio::ssl::context::tls_server);
    auto conn = std::make_shared<
        HTTP2Connection<TestStream, Http2RejectedStreamHandler>>(
        boost::asio::ssl::stream<TestStream>(std::move(stream), sslCtx),
        &handler, date, HttpType::HTTP, nullptr,
        boost::asio::ip::address_v4::loopback());
    conn->start();

    Http2ResponseFrames frames;
    for (size_t operation = 0; operation < 100 && frames.final == 0;
         operation++)
    {
        if (io.run_one() == 0)
        {
            break;
        }
        frames = parseHttp2ResponseFrames(output.str());
    }

    ASSERT_EQ(handler.authFailedCalled, 0U);
    EXPECT_EQ(handler.headersCalled, 1U);
    EXPECT_EQ(handler.bodyDispatchCount, 0U);
    EXPECT_EQ(handler.updateStartCount, 0U);
    EXPECT_EQ(frames.headers, 1U);
    EXPECT_EQ(frames.final, 1U);
    EXPECT_EQ(frames.body, "HeadersRejectedResponse");

    conn->close();
}

TEST(Http2Connection, UnauthenticatedStreamingHeadersSendOneResponse)
{
    boost::asio::io_context io;
    TestStream stream(io);
    TestStream output(io);
    stream.connect(output);

    const std::string request = makeHttp2StreamingRequest(
        "/redfish/v1/UpdateService/update-multipart/");
    boost::asio::write(output, boost::asio::buffer(request));

    Http2RejectedStreamHandler handler;
    std::function<std::string()> date([]() { return "TestTime"; });
    boost::asio::ssl::context sslCtx(boost::asio::ssl::context::tls_server);
    auto conn = std::make_shared<
        HTTP2Connection<TestStream, Http2RejectedStreamHandler>>(
        boost::asio::ssl::stream<TestStream>(std::move(stream), sslCtx),
        &handler, date, HttpType::HTTP, nullptr,
        boost::asio::ip::address_v4::loopback());
    conn->start();

    Http2ResponseFrames frames;
    for (size_t operation = 0; operation < 100 && frames.final == 0;
         operation++)
    {
        if (io.run_one() == 0)
        {
            break;
        }
        frames = parseHttp2ResponseFrames(output.str());
    }

    ASSERT_EQ(handler.authFailedCalled, 1U);
    EXPECT_EQ(handler.headersCalled, 0U);
    EXPECT_EQ(handler.bodyDispatchCount, 0U);
    EXPECT_EQ(handler.updateStartCount, 0U);
    EXPECT_EQ(frames.headers, 1U);
    EXPECT_EQ(frames.final, 1U);
    EXPECT_EQ(frames.body, "HeadersRejectedResponse");

    conn->close();
}

struct Http2DelayedResponseHandler : Http2AcceptStreamHandler
{
    void handle(const std::shared_ptr<Request>& /*req*/,
                const std::shared_ptr<bmcweb::AsyncResp>& asyncResp)
    {
        handleCount++;
        if (handleCount == 1)
        {
            heldResponse = asyncResp;
            return;
        }
        asyncResp->res.write("StreamThreeResponse");
    }

    std::shared_ptr<bmcweb::AsyncResp> heldResponse;
};

TEST(Http2Connection, ResponseAfterStreamResetKeepsConnectionUsable)
{
    boost::asio::io_context io;
    TestStream stream(io);
    TestStream output(io);
    stream.connect(output);

    Http2DelayedResponseHandler handler;
    std::function<std::string()> date([]() { return "TestTime"; });
    boost::asio::ssl::context sslCtx(boost::asio::ssl::context::tls_server);
    auto conn = std::make_shared<
        HTTP2Connection<TestStream, Http2DelayedResponseHandler>>(
        boost::asio::ssl::stream<TestStream>(std::move(stream), sslCtx),
        &handler, date, HttpType::HTTP, nullptr,
        boost::asio::ip::address_v4::loopback());
    conn->start();

    std::string request =
        makeHttp2StreamingRequest("/redfish/v1/SessionService/Sessions");
    boost::asio::write(output, boost::asio::buffer(request));
    io.poll();
    ASSERT_TRUE(handler.heldResponse);
    EXPECT_EQ(parseHttp2ResponseFrames(output.str()).headers, 0U);

    std::string reset;
    // RST_STREAM(CANCEL), with the four-byte network-order error code.
    appendHttp2Frame(reset, NGHTTP2_RST_STREAM, NGHTTP2_FLAG_NONE, 1,
                     std::string("\0\0\0\x08", 4));
    boost::asio::write(output, boost::asio::buffer(reset));
    io.restart();
    io.poll();
    handler.heldResponse.reset();
    io.restart();
    io.poll();
    EXPECT_EQ(parseHttp2ResponseFrames(output.str()).headers, 0U);

    request = makeHttp2StreamingRequest("/redfish/v1/SessionService/Sessions",
                                        3, false);
    boost::system::error_code ec;
    boost::asio::write(output, boost::asio::buffer(request), ec);
    EXPECT_FALSE(ec);
    io.restart();
    io.poll();

    Http2ResponseFrames frames = parseHttp2ResponseFrames(output.str(), 3);
    EXPECT_EQ(handler.handleCount, 2U);
    EXPECT_EQ(frames.headers, 1U);
    EXPECT_EQ(frames.final, 1U);
    EXPECT_EQ(frames.body, "StreamThreeResponse");
    conn->close();
}

TEST(Http2Connection, PendingReadAfterCloseIsNotDispatched)
{
    boost::asio::io_context io;
    TestStream stream(io);
    TestStream output(io);
    stream.connect(output);

    const std::string request =
        makeHttp2StreamingRequest("/redfish/v1/SessionService/Sessions");
    boost::asio::write(output, boost::asio::buffer(request));

    Http2RejectedStreamHandler handler;
    std::function<std::string()> date([]() { return "TestTime"; });
    boost::asio::ssl::context sslCtx(boost::asio::ssl::context::tls_server);
    auto conn = std::make_shared<
        HTTP2Connection<TestStream, Http2RejectedStreamHandler>>(
        boost::asio::ssl::stream<TestStream>(std::move(stream), sslCtx),
        &handler, date, HttpType::HTTP, nullptr,
        boost::asio::ip::address_v4::loopback());

    conn->start();
    conn->close();
    io.run();

    EXPECT_EQ(handler.headersCalled, 0U);
    EXPECT_EQ(handler.bodyDispatchCount, 0U);
}

// Matches runUntilDone() in test/http/http_connection_fuzzer.cpp: poll
// until no immediate work is left, then close the client side once (which
// may unblock a pending server read and generate more work, e.g. the
// at-limit case that never sends END_STREAM) and poll again; stop only
// once a second pass also finds nothing left to do.
void pollUntilDone(boost::asio::io_context& io, TestStream& clientSide)
{
    bool closed = false;
    while (true)
    {
        if (io.poll_one() > 0)
        {
            continue;
        }
        if (!closed)
        {
            clientSide.close();
            closed = true;
            continue;
        }
        break;
    }
}

size_t runUnboundedBodyRequest(size_t bodySize)
{
    boost::asio::io_context io;
    TestStream stream(io);
    TestStream output(io);
    stream.connect(output);

    const std::string request = makeHttp2UnboundedBodyRequest(
        "/redfish/v1/SessionService/Sessions", bodySize);
    boost::asio::write(output, boost::asio::buffer(request));

    Http2AcceptStreamHandler handler;
    std::function<std::string()> date([]() { return "TestTime"; });
    boost::asio::ssl::context sslCtx(boost::asio::ssl::context::tls_server);
    auto conn =
        std::make_shared<HTTP2Connection<TestStream, Http2AcceptStreamHandler>>(
            boost::asio::ssl::stream<TestStream>(std::move(stream), sslCtx),
            &handler, date, HttpType::HTTP, nullptr,
            boost::asio::ip::address_v4::loopback());
    conn->start();

    pollUntilDone(io, output);
    Http2ResponseFrames frames = parseHttp2ResponseFrames(output.str());
    conn->close();
    return frames.rstStreams;
}

} // namespace

TEST(Http2Connection, UnauthenticatedBodyOverLimitResetsStream)
{
    EXPECT_EQ(runUnboundedBodyRequest(loggedOutPostBodyLimit + 1), 1U);
}

TEST(Http2Connection, UnauthenticatedBodyAtLimitIsAccepted)
{
    EXPECT_EQ(runUnboundedBodyRequest(loggedOutPostBodyLimit), 0U);
}

} // namespace crow
