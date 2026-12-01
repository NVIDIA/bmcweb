// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright OpenBMC Authors
#include "async_resp.hpp"
#include "dbus_privileges.hpp"
#include "dbus_utility.hpp"
#include "http_request.hpp"
#include "routing/baserule.hpp"
#include "sessions.hpp"

#include <boost/asio/ip/address.hpp>
#include <boost/system/errc.hpp>

#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace crow
{
namespace
{

TEST(HandleRequestUserInfo, NoError)
{
    const std::shared_ptr<bmcweb::AsyncResp> asyncResp =
        std::make_shared<bmcweb::AsyncResp>();
    const boost::system::error_code ec = {};
    bool called = false;

    handleRequestUserInfo(
        asyncResp, ec,
        [&called](const dbus::utility::DBusPropertiesMap& /* userInfoMap */) {
            called = true;
        },
        {});
    EXPECT_TRUE(called);
}

TEST(HandleRequestUserInfo, GenericError)
{
    const std::shared_ptr<bmcweb::AsyncResp> asyncResp =
        std::make_shared<bmcweb::AsyncResp>();
    const boost::system::error_code ec = {1, boost::system::system_category()};
    bool called = false;
    handleRequestUserInfo(
        asyncResp, ec,
        [&called](const dbus::utility::DBusPropertiesMap& /* userInfoMap */) {
            called = true;
        },
        {});
    EXPECT_FALSE(called);
    EXPECT_EQ(asyncResp->res.resultInt(), 500);
}

TEST(HandleRequestUserInfo, UserManagerUnreachableError)
{
    const std::shared_ptr<bmcweb::AsyncResp> asyncResp =
        std::make_shared<bmcweb::AsyncResp>();
    const boost::system::error_code ec = {boost::system::errc::host_unreachable,
                                          boost::system::system_category()};

    bool called = false;
    handleRequestUserInfo(
        asyncResp, ec,
        [&called](const dbus::utility::DBusPropertiesMap& /* userInfoMap */) {
            called = true;
        },
        {});
    EXPECT_FALSE(called);
    EXPECT_EQ(asyncResp->res.resultInt(), 500);
}

TEST(HandleRequestUserInfo, UnauthorizedError)
{
    const std::shared_ptr<bmcweb::AsyncResp> asyncResp =
        std::make_shared<bmcweb::AsyncResp>();
    const boost::system::error_code ec = {boost::system::errc::io_error,
                                          boost::system::system_category()};

    bool called = false;
    handleRequestUserInfo(
        asyncResp, ec,
        [&called](const dbus::utility::DBusPropertiesMap& /* userInfoMap */) {
            called = true;
        },
        {});
    EXPECT_FALSE(called);
    EXPECT_EQ(asyncResp->res.resultInt(), 401);
}
dbus::utility::DBusPropertiesMap makeUserInfo(bool enabled, bool locked,
                                              bool remote = false)
{
    dbus::utility::DBusPropertiesMap map;
    map.emplace_back("UserPrivilege", std::string("priv-admin"));
    map.emplace_back("RemoteUser", remote);
    map.emplace_back("UserPasswordExpired", false);
    map.emplace_back("UserGroups",
                     std::vector<std::string>{"redfish-hostiface"});
    map.emplace_back("UserEnabled", enabled);
    map.emplace_back("UserLockedForFailedAttempt", locked);
    return map;
}

persistent_data::UserSession makeSession(persistent_data::SessionType type)
{
    persistent_data::UserSession session;
    session.username = "secadm";
    session.sessionType = type;
    return session;
}

TEST(PopulateUserInfo, EnabledUnlockedOk)
{
    persistent_data::UserSession session =
        makeSession(persistent_data::SessionType::MutualTLS);
    EXPECT_EQ(populateUserInfo(session, makeUserInfo(true, false)),
              UserInfoResult::Ok);
    EXPECT_EQ(session.userRole, "priv-admin");
}

TEST(PopulateUserInfo, DisabledRejectedForAllSessionTypes)
{
    for (persistent_data::SessionType type :
         {persistent_data::SessionType::MutualTLS,
          persistent_data::SessionType::Session,
          persistent_data::SessionType::Cookie,
          persistent_data::SessionType::Basic})
    {
        persistent_data::UserSession session = makeSession(type);
        EXPECT_EQ(populateUserInfo(session, makeUserInfo(false, false)),
                  UserInfoResult::AccountDisabled);
    }
}

TEST(PopulateUserInfo, LockedRejectedForMutualTls)
{
    persistent_data::UserSession session =
        makeSession(persistent_data::SessionType::MutualTLS);
    EXPECT_EQ(populateUserInfo(session, makeUserInfo(true, true)),
              UserInfoResult::AccountDisabled);
}

TEST(PopulateUserInfo, LockedPreOpenSessionSurvives)
{
    persistent_data::UserSession session =
        makeSession(persistent_data::SessionType::Session);
    EXPECT_EQ(populateUserInfo(session, makeUserInfo(true, true)),
              UserInfoResult::Ok);
}

TEST(PopulateUserInfo, RemoteDisabledLockedUserIsNotRejected)
{
    persistent_data::UserSession session =
        makeSession(persistent_data::SessionType::MutualTLS);
    EXPECT_EQ(populateUserInfo(session, makeUserInfo(false, true, true)),
              UserInfoResult::Ok);
}

TEST(PopulateUserInfo, MissingAccountStatePropertiesIsNotRejected)
{
    dbus::utility::DBusPropertiesMap map = makeUserInfo(true, false);
    std::erase_if(map, [](const auto& property) {
        return property.first == "UserEnabled" ||
               property.first == "UserLockedForFailedAttempt";
    });
    persistent_data::UserSession session =
        makeSession(persistent_data::SessionType::MutualTLS);
    EXPECT_EQ(populateUserInfo(session, map), UserInfoResult::Ok);
}

TEST(PopulateUserInfo, EnabledPropertyWithoutLockedPropertyIsEnforced)
{
    for (bool enabled : {false, true})
    {
        dbus::utility::DBusPropertiesMap map = makeUserInfo(enabled, false);
        std::erase_if(map, [](const auto& property) {
            return property.first == "UserLockedForFailedAttempt";
        });
        persistent_data::UserSession session =
            makeSession(persistent_data::SessionType::MutualTLS);
        EXPECT_EQ(populateUserInfo(session, map),
                  enabled ? UserInfoResult::Ok
                          : UserInfoResult::AccountDisabled);
    }
}

TEST(PopulateUserInfo, LockedPropertyWithoutEnabledPropertyIsEnforced)
{
    for (bool locked : {false, true})
    {
        dbus::utility::DBusPropertiesMap map = makeUserInfo(true, locked);
        std::erase_if(map, [](const auto& property) {
            return property.first == "UserEnabled";
        });
        persistent_data::UserSession session =
            makeSession(persistent_data::SessionType::MutualTLS);
        EXPECT_EQ(populateUserInfo(session, map),
                  locked ? UserInfoResult::AccountDisabled
                         : UserInfoResult::Ok);
    }
}

TEST(AfterGetUserInfo, DisabledUserGets401)
{
    const std::shared_ptr<bmcweb::AsyncResp> asyncResp =
        std::make_shared<bmcweb::AsyncResp>();
    bool called = false;
    auto session = std::make_shared<persistent_data::UserSession>(
        makeSession(persistent_data::SessionType::MutualTLS));
    std::move_only_function<void()> callback = [&called]() { called = true; };
    afterGetUserInfo(asyncResp, session, callback, makeUserInfo(false, false));
    EXPECT_FALSE(called);
    EXPECT_EQ(asyncResp->res.resultInt(), 401);
}

class StubRule : public BaseRule
{
  public:
    StubRule() : BaseRule("/stub") {}
    void validate() override {}
    void handle(Request& /*req*/,
                const std::shared_ptr<bmcweb::AsyncResp>& /*asyncResp*/,
                const std::vector<std::string>& /*params*/) override
    {}
};

TEST(AfterGetUserInfoValidate, DisabledUserGets401)
{
    const std::shared_ptr<bmcweb::AsyncResp> asyncResp =
        std::make_shared<bmcweb::AsyncResp>();
    Request req;
    req.session = std::make_shared<persistent_data::UserSession>(
        makeSession(persistent_data::SessionType::MutualTLS));
    StubRule rule;
    EXPECT_FALSE(afterGetUserInfoValidate(req, asyncResp, rule,
                                          makeUserInfo(false, false)));
    EXPECT_EQ(asyncResp->res.resultInt(), 401);
}

// Builds a request on an mTLS connection whose session is still pending.
Request makeMtlsRequest(
    const std::shared_ptr<persistent_data::MtlsSessionGuard>& guard)
{
    Request req;
    req.mtlsGuard = guard;
    req.session = guard->session();
    return req;
}

TEST(AfterGetUserInfoValidate, FailedGetUserInfoLeavesMtlsSessionUnregistered)
{
    auto& store = persistent_data::SessionStore::getInstance();
    const size_t before = store.getAllUniqueIds().size();
    const size_t refsBefore = store.mtlsRefCounts.size();
    for (auto error :
         {boost::system::errc::io_error, boost::system::errc::host_unreachable})
    {
        auto guard = persistent_data::SessionStore::createMtlsGuard(
            "nobody", boost::asio::ip::make_address("10.20.0.3"));
        ASSERT_NE(guard, nullptr);
        Request req = makeMtlsRequest(guard);
        auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
        StubRule rule;
        bool validated = false;
        bool completed = false;
        handleRequestUserInfo(
            asyncResp, make_error_code(error),
            [&](const dbus::utility::DBusPropertiesMap& userInfo) {
                validated =
                    afterGetUserInfoValidate(req, asyncResp, rule, userInfo);
            },
            {}, [&]() { completed = true; });

        EXPECT_FALSE(validated);
        EXPECT_TRUE(completed);
        EXPECT_EQ(asyncResp->res.resultInt(),
                  error == boost::system::errc::io_error ? 401 : 500);
        EXPECT_FALSE(guard->isRegistered());
        EXPECT_EQ(store.getAllUniqueIds().size(), before);
        EXPECT_EQ(store.mtlsRefCounts.size(), refsBefore);
    }
}

TEST(AfterGetUserInfoValidate, MalformedUserInfoLeavesMtlsSessionUnregistered)
{
    auto& store = persistent_data::SessionStore::getInstance();
    const size_t before = store.getAllUniqueIds().size();
    const size_t refsBefore = store.mtlsRefCounts.size();
    auto guard = persistent_data::SessionStore::createMtlsGuard(
        "user", boost::asio::ip::make_address("10.20.0.4"));
    ASSERT_NE(guard, nullptr);
    Request req = makeMtlsRequest(guard);
    auto asyncResp = std::make_shared<bmcweb::AsyncResp>();
    StubRule rule;

    EXPECT_FALSE(afterGetUserInfoValidate(req, asyncResp, rule, {}));
    EXPECT_EQ(asyncResp->res.resultInt(), 500);
    EXPECT_FALSE(guard->isRegistered());
    EXPECT_EQ(store.getAllUniqueIds().size(), before);
    EXPECT_EQ(store.mtlsRefCounts.size(), refsBefore);
}

TEST(AfterGetUserInfoValidate, FailedMtlsLoginLeavesNoSession)
{
    persistent_data::SessionStore& store =
        persistent_data::SessionStore::getInstance();
    const size_t before = store.getAllUniqueIds().size();
    auto guard = persistent_data::SessionStore::createMtlsGuard(
        "user", boost::asio::ip::make_address("10.20.0.1"));
    ASSERT_NE(guard, nullptr);
    Request req = makeMtlsRequest(guard);
    const std::shared_ptr<bmcweb::AsyncResp> asyncResp =
        std::make_shared<bmcweb::AsyncResp>();
    StubRule rule;

    // Disabled account: refused, so the session is never registered.
    EXPECT_FALSE(afterGetUserInfoValidate(req, asyncResp, rule,
                                          makeUserInfo(false, false)));
    EXPECT_EQ(asyncResp->res.resultInt(), 401);
    EXPECT_FALSE(guard->isRegistered());
    EXPECT_EQ(store.getAllUniqueIds().size(), before);

    // Locked account: same.
    const std::shared_ptr<bmcweb::AsyncResp> lockedResp =
        std::make_shared<bmcweb::AsyncResp>();
    EXPECT_FALSE(afterGetUserInfoValidate(req, lockedResp, rule,
                                          makeUserInfo(true, true)));
    EXPECT_FALSE(guard->isRegistered());

    guard.reset();
    EXPECT_EQ(store.getAllUniqueIds().size(), before);
}

TEST(AfterGetUserInfoValidate, SuccessRegistersMtlsSessionOnce)
{
    persistent_data::SessionStore& store =
        persistent_data::SessionStore::getInstance();
    const size_t before = store.getAllUniqueIds().size();
    const boost::asio::ip::address ip =
        boost::asio::ip::make_address("10.20.0.2");
    auto guardA = persistent_data::SessionStore::createMtlsGuard("user", ip);
    auto guardB = persistent_data::SessionStore::createMtlsGuard("user", ip);
    ASSERT_NE(guardA, nullptr);
    ASSERT_NE(guardB, nullptr);
    StubRule rule;
    // No route privileges are required, so a valid account authenticates.
    Request reqA = makeMtlsRequest(guardA);
    Request reqA2 = makeMtlsRequest(guardA);
    Request reqB = makeMtlsRequest(guardB);
    const std::shared_ptr<bmcweb::AsyncResp> asyncResp =
        std::make_shared<bmcweb::AsyncResp>();

    EXPECT_EQ(store.getAllUniqueIds().size(), before);
    EXPECT_TRUE(afterGetUserInfoValidate(reqA, asyncResp, rule,
                                         makeUserInfo(true, false)));
    EXPECT_TRUE(guardA->isRegistered());
    EXPECT_EQ(reqA.session, guardA->session());
    EXPECT_EQ(store.getAllUniqueIds().size(), before + 1);

    // A second request on the same connection does not register again.
    EXPECT_TRUE(afterGetUserInfoValidate(reqA2, asyncResp, rule,
                                         makeUserInfo(true, false)));
    EXPECT_EQ(store.getAllUniqueIds().size(), before + 1);

    // A second connection from the same user and IP shares the session.
    EXPECT_TRUE(afterGetUserInfoValidate(reqB, asyncResp, rule,
                                         makeUserInfo(true, false)));
    EXPECT_EQ(guardA->session(), guardB->session());
    EXPECT_EQ(store.getAllUniqueIds().size(), before + 1);

    // The requests share ownership of their connection's guard, as a real
    // Request does. Drop those references, as happens when each request
    // completes, so resetting a guard below closes that connection.
    reqA.mtlsGuard = nullptr;
    reqA2.mtlsGuard = nullptr;
    reqB.mtlsGuard = nullptr;

    // The session stays listed until the last connection closes.
    guardA.reset();
    EXPECT_EQ(store.getAllUniqueIds().size(), before + 1);
    guardB.reset();
    EXPECT_EQ(store.getAllUniqueIds().size(), before);
}
} // namespace
} // namespace crow
