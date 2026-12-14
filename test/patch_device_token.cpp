#include "td/db/BinlogKeyValue.h"
#include "td/db/binlog/Binlog.h"
#include "td/mtproto/AuthKey.h"
#include "td/telegram/Client.h"
#include "td/telegram/DeviceTokenManager.h"
#include "td/telegram/LoginPlatform.h"
#include "td/telegram/logevent/LogEvent.h"
#include "td/utils/Status.h"
#include "td/utils/Time.h"
#include "td/utils/misc.h"
#include "td/utils/port/Clocks.h"
#include "td/utils/port/path.h"
#include "td/utils/tests.h"
#include "td/utils/tl_helpers.h"

#include <memory>

namespace {

void seed_authorized_binlog(const td::string &dir, const td::string &token_key, const td::string &token_val,
                            const td::string &sync_time_key, const td::string &sync_time_val) {
  td::string raw_key(256, '\0');
  for (size_t i = 0; i < raw_key.size(); i++) {
    raw_key[i] = static_cast<char>((i * 17 + 5) & 0xff);
  }
  auto binlog = std::make_shared<td::Binlog>();
  td::BinlogKeyValue<td::Binlog> pmc;
  pmc.external_init_begin(static_cast<td::int32>(td::LogEvent::HandlerType::BinlogPmcMagic));
  binlog
      ->init(dir + TD_DIR_SLASH + "td.binlog",
             [&](const td::BinlogEvent &event) {
               if (event.type_ == td::LogEvent::HandlerType::BinlogPmcMagic) {
                 pmc.external_init_handle(event);
               }
             })
      .ensure();
  pmc.external_init_finish(binlog);
  pmc.set("auth", "ok");
  pmc.set("main_dc_id", "2");
  pmc.set("my_id", "42");
  td::mtproto::AuthKey auth_key(td::uint64{987654321}, td::string(raw_key));
  auth_key.set_auth_flag(true);
  pmc.set("auth2", td::serialize(auth_key));
  if (!token_key.empty()) {
    pmc.set(token_key, token_val);
  }
  if (!sync_time_key.empty()) {
    pmc.set(sync_time_key, sync_time_val);
  }
  binlog->close().ensure();
}

void verify_recent_sync_short_circuits_register(td::ClientManager::LoginPlatform platform, td::int32 token_type,
                                                const td::string &token_str,
                                                td::td_api::object_ptr<td::td_api::DeviceToken> td_token) {
  auto dir = td::mkdtemp(td::CSlice(), "tdpatch-devtok-").move_as_ok();
  auto recent_ts = static_cast<td::int64>(td::Clocks::system()) - 60;
  seed_authorized_binlog(dir, PSTRING() << "device_token" << token_type, "=" + token_str,
                         td::DeviceTokenManager::get_sync_time_database_key(token_type), td::to_string(recent_ts));

  td::ClientManager manager;
  auto client_id = manager.create_client_id(platform);
  ASSERT_TRUE(client_id > 0);

  manager.send(client_id, 1,
               td::td_api::make_object<td::td_api::setNetworkType>(
                   td::td_api::make_object<td::td_api::networkTypeNone>()));
  auto params = td::td_api::make_object<td::td_api::setTdlibParameters>();
  params->database_directory_ = dir;
  params->files_directory_ = dir;
  params->api_id_ = platform == td::ClientManager::LoginPlatform::Ios ? 8 : 4;
  params->api_hash_ = "0123456789abcdef0123456789abcdef";
  params->device_model_ = platform == td::ClientManager::LoginPlatform::Ios ? "iPhone 15 Pro" : "Pixel 9";
  params->system_version_ = platform == td::ClientManager::LoginPlatform::Ios ? "18.3.1" : "SDK 35";
  params->application_version_ = "13.4.6 (74211)";
  params->system_language_code_ = "en";
  manager.send(client_id, 2, std::move(params));

  bool got_ready = false;
  bool got_params_ok = false;
  auto deadline = td::Timestamp::in(10.0);
  while ((!got_ready || !got_params_ok) && !deadline.is_in_past()) {
    auto resp = manager.receive(1.0);
    if (resp.client_id != client_id || resp.object == nullptr) {
      continue;
    }
    if (resp.request_id == 2) {
      ASSERT_EQ(td::td_api::ok::ID, resp.object->get_id());
      got_params_ok = true;
    } else if (resp.request_id == 0 && resp.object->get_id() == td::td_api::updateAuthorizationState::ID) {
      auto *upd = static_cast<td::td_api::updateAuthorizationState *>(resp.object.get());
      if (upd->authorization_state_->get_id() == td::td_api::authorizationStateReady::ID) {
        got_ready = true;
      }
    }
  }
  ASSERT_TRUE(got_params_ok);
  ASSERT_TRUE(got_ready);

  // Under networkTypeNone, registerDevice can only return immediately if startup kept State::Sync
  // (did not needlessly transition to Reregister) and short-circuited without a network RPC.
  manager.send(client_id, 3, td::td_api::make_object<td::td_api::registerDevice>(std::move(td_token), td::vector<td::int64>{}));
  bool got_reg = false;
  deadline = td::Timestamp::in(5.0);
  while (!got_reg && !deadline.is_in_past()) {
    auto resp = manager.receive(1.0);
    if (resp.client_id == client_id && resp.request_id == 3 && resp.object != nullptr) {
      ASSERT_EQ(td::td_api::pushReceiverId::ID, resp.object->get_id());
      auto *id_obj = static_cast<td::td_api::pushReceiverId *>(resp.object.get());
      ASSERT_EQ(td::int64{42}, id_obj->id_);
      got_reg = true;
    }
  }
  ASSERT_TRUE(got_reg);

  manager.send(client_id, 4, td::td_api::make_object<td::td_api::close>());
  bool closed = false;
  deadline = td::Timestamp::in(10.0);
  while (!closed && !deadline.is_in_past()) {
    auto resp = manager.receive(1.0);
    if (resp.client_id == client_id && resp.request_id == 0 && resp.object != nullptr &&
        resp.object->get_id() == td::td_api::updateAuthorizationState::ID) {
      auto *upd = static_cast<td::td_api::updateAuthorizationState *>(resp.object.get());
      if (upd->authorization_state_->get_id() == td::td_api::authorizationStateClosed::ID) {
        closed = true;
      }
    }
  }
  ASSERT_TRUE(closed);
  td::rmrf(dir).ensure();
}

}  // namespace

TEST(Patch, DeviceTokenManagerPolicyRules) {
  ASSERT_EQ("device_token_sync_time1", td::DeviceTokenManager::get_sync_time_database_key(1));
  ASSERT_EQ("device_token_sync_time2", td::DeviceTokenManager::get_sync_time_database_key(2));

  const td::int64 now = 1800000000;
  ASSERT_TRUE(td::DeviceTokenManager::should_reregister_on_startup(0, now));
  ASSERT_TRUE(td::DeviceTokenManager::should_reregister_on_startup(-1, now));
  ASSERT_TRUE(!td::DeviceTokenManager::should_reregister_on_startup(now + 100, now));
  ASSERT_TRUE(!td::DeviceTokenManager::should_reregister_on_startup(now - 86399, now));
  ASSERT_TRUE(td::DeviceTokenManager::should_reregister_on_startup(now - 86400, now));
  ASSERT_TRUE(td::DeviceTokenManager::should_reregister_on_startup(now - 200000, now));

  ASSERT_TRUE(td::DeviceTokenManager::is_invalid_token_error(td::Status::Error(400, "TOKEN_INVALID")));
  ASSERT_TRUE(td::DeviceTokenManager::is_invalid_token_error(td::Status::Error(400, "TOKEN_TYPE_INVALID")));
  ASSERT_TRUE(!td::DeviceTokenManager::is_invalid_token_error(td::Status::Error(406, "FROZEN_METHOD_INVALID")));
  ASSERT_TRUE(!td::DeviceTokenManager::is_invalid_token_error(td::Status::Error(400, "BAD_REQUEST")));
  ASSERT_TRUE(!td::DeviceTokenManager::is_invalid_token_error(td::Status::Error(500, "TOKEN_INVALID")));

  ASSERT_TRUE(td::DeviceTokenManager::is_permanent_register_error(td::Status::Error(400, "TOKEN_INVALID")));
  ASSERT_TRUE(td::DeviceTokenManager::is_permanent_register_error(td::Status::Error(401, "AUTH_KEY_UNREGISTERED")));
  ASSERT_TRUE(td::DeviceTokenManager::is_permanent_register_error(td::Status::Error(403, "FORBIDDEN")));
  ASSERT_TRUE(td::DeviceTokenManager::is_permanent_register_error(td::Status::Error(406, "FROZEN_METHOD_INVALID")));
  ASSERT_TRUE(td::DeviceTokenManager::is_permanent_register_error(td::Status::Error(420, "FROZEN_METHOD_INVALID")));
  ASSERT_TRUE(!td::DeviceTokenManager::is_permanent_register_error(td::Status::Error(429, "Too Many Requests: retry after 30")));
  ASSERT_TRUE(!td::DeviceTokenManager::is_permanent_register_error(td::Status::Error(500, "INTERNAL")));
  ASSERT_TRUE(!td::DeviceTokenManager::is_permanent_register_error(td::Status::Error(503, "Service Unavailable")));
}

TEST(Patch, DeviceTokenManagerStartupThrottleOfflineAndroidAndIOS) {
  verify_recent_sync_short_circuits_register(
      td::ClientManager::LoginPlatform::Android, 2, "synthetic_fcm_token_for_offline_test",
      td::td_api::make_object<td::td_api::deviceTokenFirebaseCloudMessaging>("synthetic_fcm_token_for_offline_test", false));

  verify_recent_sync_short_circuits_register(
      td::ClientManager::LoginPlatform::Ios, 1, "00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff",
      td::td_api::make_object<td::td_api::deviceTokenApplePush>(
          "00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff", false));
}
