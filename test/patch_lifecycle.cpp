#include "td/actor/ConcurrentScheduler.h"
#include "td/actor/actor.h"
#include "td/db/BinlogKeyValue.h"
#include "td/db/binlog/Binlog.h"
#include "td/mtproto/AuthKey.h"
#include "td/telegram/Client.h"
#include "td/telegram/Global.h"
#include "td/telegram/MainSessionSnapshotWaiter.h"
#include "td/telegram/SendCodeHelper.h"
#include "td/telegram/Td.h"
#include "td/telegram/TdCallback.h"
#include "td/telegram/logevent/LogEvent.h"
#include "td/telegram/net/MtprotoHeader.h"
#include "td/utils/port/path.h"
#include "td/utils/port/thread.h"
#include "td/utils/port/thread_local.h"
#include "td/utils/tests.h"
#include "td/utils/Time.h"
#include "td/utils/tl_helpers.h"
#include "td/utils/tl_parsers.h"

#include <atomic>
#include <chrono>
#include <thread>

namespace {

td::td_api::object_ptr<td::td_api::setTdlibParameters> make_offline_params(const td::string &dir, td::int32 api_id,
                                                                            const td::string &device_model,
                                                                            const td::string &system_version,
                                                                            const td::string &app_version,
                                                                            const td::string &sys_lang) {
  auto parameters = td::td_api::make_object<td::td_api::setTdlibParameters>();
  parameters->database_directory_ = dir;
  parameters->files_directory_ = dir;
  parameters->api_id_ = api_id;
  parameters->api_hash_ = "0123456789abcdef0123456789abcdef";
  parameters->device_model_ = device_model;
  parameters->system_version_ = system_version;
  parameters->application_version_ = app_version;
  parameters->system_language_code_ = sys_lang;
  return parameters;
}

struct ParsedInitHeader {
  td::int32 layer = 0;
  td::int32 api_id = 0;
  td::string device_model;
  td::string system_version;
  td::string app_version;
  td::string system_lang_code;
  td::string lang_pack;
  td::string lang_code;
  td::string params_channel;
  double tz_offset = -999999.0;
  bool has_tz_offset = false;
};

ParsedInitHeader parse_init_header(const td::string &bytes) {
  ParsedInitHeader out;
  td::TlParser parser(bytes);
  ASSERT_EQ(static_cast<td::int32>(0xda9b0d0d), parser.fetch_int());
  out.layer = parser.fetch_int();
  ASSERT_EQ(static_cast<td::int32>(0xc1cd5ea9), parser.fetch_int());
  auto flags = parser.fetch_int();
  out.api_id = parser.fetch_int();
  out.device_model = parser.fetch_string<td::string>();
  out.system_version = parser.fetch_string<td::string>();
  out.app_version = parser.fetch_string<td::string>();
  out.system_lang_code = parser.fetch_string<td::string>();
  out.lang_pack = parser.fetch_string<td::string>();
  out.lang_code = parser.fetch_string<td::string>();
  if ((flags & (1 << 0)) != 0) {
    ASSERT_EQ(static_cast<td::int32>(0x75588b3f), parser.fetch_int());
    (void)parser.fetch_string<td::string>();
    (void)parser.fetch_int();
  }
  if ((flags & (1 << 1)) != 0) {
    // telegram_api::jsonObject#99c1d49d
    ASSERT_EQ(static_cast<td::int32>(0x99c1d49d), parser.fetch_int());
    // vector#1cb5c415
    ASSERT_EQ(static_cast<td::int32>(0x1cb5c415), parser.fetch_int());
    auto count = parser.fetch_int();
    for (td::int32 i = 0; i < count; i++) {
      // jsonObjectValue#c0de1bd9
      ASSERT_EQ(static_cast<td::int32>(0xc0de1bd9), parser.fetch_int());
      auto key = parser.fetch_string<td::string>();
      auto val_id = parser.fetch_int();
      if (val_id == static_cast<td::int32>(0xb71e767a)) {  // jsonString
        auto val = parser.fetch_string<td::string>();
        if (key == "channel") {
          out.params_channel = val;
        }
      } else if (val_id == static_cast<td::int32>(0x2be0dfa4)) {  // jsonNumber
        auto val = parser.fetch_double();
        if (key == "tz_offset") {
          out.tz_offset = val;
          out.has_tz_offset = true;
        }
      } else {
        LOG(FATAL) << "Unexpected json value constructor: " << val_id;
      }
    }
  }
  parser.fetch_end();
  ASSERT_TRUE(parser.get_error() == nullptr);
  return out;
}

class DualHeaderProbe final : public td::Actor {
 public:
  struct Spec {
    td::string dir;
    td::LoginPlatform platform;
    td::int32 api_id;
    td::string device_model;
    td::string system_version;
    td::string app_version;
    td::string sys_lang;
    td::string lang_pack;
    td::string lang_code;
    td::string conn_params;
    td::int64 utc_offset;
  };

  DualHeaderProbe(Spec a, Spec b, ParsedInitHeader *out_a, ParsedInitHeader *out_b, td::LoginPlatform *plat_a,
                  td::LoginPlatform *plat_b, bool *done)
      : spec_a_(std::move(a))
      , spec_b_(std::move(b))
      , out_a_(out_a)
      , out_b_(out_b)
      , plat_a_(plat_a)
      , plat_b_(plat_b)
      , done_(done) {
  }

  void on_init_ok(int idx, ParsedInitHeader header, td::LoginPlatform platform) {
    if (idx == 0) {
      *out_a_ = std::move(header);
      *plat_a_ = platform;
      td::send_closure(td_a_, &td::Td::request, 100, td::td_api::make_object<td::td_api::close>());
    } else {
      *out_b_ = std::move(header);
      *plat_b_ = platform;
      td::send_closure(td_b_, &td::Td::request, 100, td::td_api::make_object<td::td_api::close>());
    }
  }

  void on_closed(int idx) {
    if (idx == 0) {
      td_a_.reset();
    } else {
      td_b_.reset();
    }
  }

  void on_destroyed() {
    if (++destroyed_count_ == 2) {
      *done_ = true;
      td::Scheduler::instance()->finish();
      stop();
    }
  }

 private:
  class Callback final : public td::TdCallback {
   public:
    Callback(td::ActorId<DualHeaderProbe> owner, int idx) : owner_(owner), idx_(idx) {
    }
    ~Callback() final {
      td::send_closure_later(owner_, &DualHeaderProbe::on_destroyed);
    }
    void on_result(td::uint64 id, td::td_api::object_ptr<td::td_api::Object> result) final {
      if (id == 6) {
        auto header = parse_init_header(td::G()->mtproto_header().get_default_header());
        auto platform = td::G()->get_login_platform();
        td::send_closure_later(owner_, &DualHeaderProbe::on_init_ok, idx_, std::move(header), platform);
      } else if (id == 0 && result->get_id() == td::td_api::updateAuthorizationState::ID &&
                 static_cast<td::td_api::updateAuthorizationState *>(result.get())->authorization_state_->get_id() ==
                     td::td_api::authorizationStateClosed::ID) {
        td::send_closure_later(owner_, &DualHeaderProbe::on_closed, idx_);
      }
    }
    void on_error(td::uint64 id, td::td_api::object_ptr<td::td_api::error> error) final {
      LOG(FATAL) << "DualHeaderProbe client " << idx_ << " request " << id << " failed: " << td::td_api::to_string(error);
    }

   private:
    td::ActorId<DualHeaderProbe> owner_;
    int idx_;
  };

  void start_client(td::ActorOwn<td::Td> &td_actor, const Spec &spec, int idx) {
    td::Td::Options opts;
    opts.login_platform = spec.platform;
    td_actor = td::create_actor<td::Td>("DualTd", td::make_unique<Callback>(actor_id(this), idx), std::move(opts));
    td::send_closure(td_actor, &td::Td::request, 1,
                     td::td_api::make_object<td::td_api::setNetworkType>(
                         td::td_api::make_object<td::td_api::networkTypeNone>()));
    td::send_closure(td_actor, &td::Td::request, 2,
                     td::td_api::make_object<td::td_api::setOption>(
                         "localization_target", td::td_api::make_object<td::td_api::optionValueString>(spec.lang_pack)));
    td::send_closure(td_actor, &td::Td::request, 3,
                     td::td_api::make_object<td::td_api::setOption>(
                         "language_pack_id", td::td_api::make_object<td::td_api::optionValueString>(spec.lang_code)));
    td::send_closure(td_actor, &td::Td::request, 4,
                     td::td_api::make_object<td::td_api::setOption>(
                         "connection_parameters", td::td_api::make_object<td::td_api::optionValueString>(spec.conn_params)));
    td::send_closure(td_actor, &td::Td::request, 5,
                     td::td_api::make_object<td::td_api::setOption>(
                         "utc_time_offset", td::td_api::make_object<td::td_api::optionValueInteger>(spec.utc_offset)));
    td::send_closure(td_actor, &td::Td::request, 6,
                     make_offline_params(spec.dir, spec.api_id, spec.device_model, spec.system_version,
                                         spec.app_version, spec.sys_lang));
  }

  void start_up() final {
    start_client(td_a_, spec_a_, 0);
    start_client(td_b_, spec_b_, 1);
    set_timeout_in(20);
  }

  void timeout_expired() final {
    LOG(FATAL) << "DualHeaderProbe timed out";
  }

  Spec spec_a_;
  Spec spec_b_;
  ParsedInitHeader *out_a_;
  ParsedInitHeader *out_b_;
  td::LoginPlatform *plat_a_;
  td::LoginPlatform *plat_b_;
  bool *done_;
  int destroyed_count_ = 0;
  td::ActorOwn<td::Td> td_a_;
  td::ActorOwn<td::Td> td_b_;
};

}  // namespace

TEST(Patch, DualClientLoginPlatformIsolationAndImmutability) {
  auto dir_android = td::mkdtemp(td::CSlice(), "tdpatch-android-").move_as_ok();
  auto dir_ios = td::mkdtemp(td::CSlice(), "tdpatch-ios-").move_as_ok();
  auto dir_native = td::mkdtemp(td::CSlice(), "tdpatch-native-").move_as_ok();

  {
    td::ClientManager manager;

    // Invalid platform values must be rejected rather than guessed or defaulted.
    ASSERT_EQ(0, manager.create_client_id(static_cast<td::ClientManager::LoginPlatform>(-1)));
    ASSERT_EQ(0, manager.create_client_id(static_cast<td::ClientManager::LoginPlatform>(99)));

    auto android_id = manager.create_client_id(td::ClientManager::LoginPlatform::Android);
    auto ios_id = manager.create_client_id(td::ClientManager::LoginPlatform::Ios);
    auto native_id = manager.create_client_id();
    ASSERT_TRUE(android_id > 0);
    ASSERT_TRUE(ios_id > 0);
    ASSERT_TRUE(native_id > 0);

    // Deliberately use identical api_id and misleading device strings to prove platform is NOT inferred from them.
    auto init_client = [&](td::ClientManager::ClientId cid, const td::string &dir, const td::string &device,
                           td::int64 utc_offset) {
      manager.send(cid, 1,
                   td::td_api::make_object<td::td_api::setNetworkType>(
                       td::td_api::make_object<td::td_api::networkTypeNone>()));
      manager.send(cid, 2,
                   td::td_api::make_object<td::td_api::setOption>(
                       "utc_time_offset", td::td_api::make_object<td::td_api::optionValueInteger>(utc_offset)));
      manager.send(cid, 3, make_offline_params(dir, 12345, device, "HostOS", "1.0.0", "en"));
    };

    init_client(android_id, dir_android, "iPhone 16 Pro", 0);
    init_client(ios_id, dir_ios, "Pixel 9", 0);
    init_client(native_id, dir_native, "Desktop Linux", 3600);

    // Query login_platform and utc_time_offset, and attempt to mutate login_platform after init.
    int init_ok = 0;
    auto deadline = td::Timestamp::in(15.0);
    while (init_ok < 3 && !deadline.is_in_past()) {
      auto resp = manager.receive(1.0);
      if (resp.request_id == 3) {
        ASSERT_EQ(td::td_api::ok::ID, resp.object->get_id());
        init_ok++;
      }
    }
    ASSERT_EQ(3, init_ok);

    for (auto cid : {android_id, ios_id, native_id}) {
      manager.send(cid, 10, td::td_api::make_object<td::td_api::getOption>("login_platform"));
      manager.send(cid, 11, td::td_api::make_object<td::td_api::getOption>("utc_time_offset"));
      manager.send(cid, 12,
                   td::td_api::make_object<td::td_api::setOption>(
                       "login_platform", td::td_api::make_object<td::td_api::optionValueString>("ios")));
      manager.send(cid, 13, td::td_api::make_object<td::td_api::getOption>("login_platform"));
    }

    int checks_done = 0;
    deadline = td::Timestamp::in(15.0);
    while (checks_done < 12 && !deadline.is_in_past()) {
      auto resp = manager.receive(1.0);
      if (resp.object == nullptr || resp.request_id < 10 || resp.request_id > 13) {
        continue;
      }
      td::string want_platform = resp.client_id == android_id ? "android" : (resp.client_id == ios_id ? "ios" : "native");
      td::int64 want_utc = resp.client_id == native_id ? 3600 : 0;
      if (resp.request_id == 10 || resp.request_id == 13) {
        ASSERT_EQ(td::td_api::optionValueString::ID, resp.object->get_id());
        ASSERT_EQ(want_platform, static_cast<td::td_api::optionValueString *>(resp.object.get())->value_);
        checks_done++;
      } else if (resp.request_id == 11) {
        ASSERT_EQ(td::td_api::optionValueInteger::ID, resp.object->get_id());
        ASSERT_EQ(want_utc, static_cast<td::td_api::optionValueInteger *>(resp.object.get())->value_);
        checks_done++;
      } else if (resp.request_id == 12) {
        ASSERT_EQ(td::td_api::error::ID, resp.object->get_id());
        ASSERT_EQ(400, static_cast<td::td_api::error *>(resp.object.get())->code_);
        checks_done++;
      }
    }
    ASSERT_EQ(12, checks_done);

    for (auto cid : {android_id, ios_id, native_id}) {
      manager.send(cid, 20, td::td_api::make_object<td::td_api::close>());
    }
    int closed = 0;
    deadline = td::Timestamp::in(15.0);
    while (closed < 3 && !deadline.is_in_past()) {
      auto resp = manager.receive(1.0);
      if (resp.request_id == 0 && resp.object != nullptr &&
          resp.object->get_id() == td::td_api::updateAuthorizationState::ID &&
          static_cast<td::td_api::updateAuthorizationState *>(resp.object.get())->authorization_state_->get_id() ==
              td::td_api::authorizationStateClosed::ID) {
        closed++;
      }
    }
    ASSERT_EQ(3, closed);
  }

  // Verify first MtprotoHeader identity, language, connection_parameters, and utc_time_offset=0 isolation.
  {
    auto hdr_dir_a = td::mkdtemp(td::CSlice(), "tdpatch-hdra-").move_as_ok();
    auto hdr_dir_b = td::mkdtemp(td::CSlice(), "tdpatch-hdrb-").move_as_ok();
    td::clear_thread_locals();
    ParsedInitHeader hdr_a;
    ParsedInitHeader hdr_b;
    td::LoginPlatform plat_a = td::LoginPlatform::Native;
    td::LoginPlatform plat_b = td::LoginPlatform::Native;
    bool done = false;
    td::ConcurrentScheduler scheduler(0, 0);
    {
      auto guard = scheduler.get_main_guard();
      DualHeaderProbe::Spec spec_a{hdr_dir_a, td::LoginPlatform::Android, 20001, "Pixel 8 Pro", "SDK 34",
                                   "11.7.0", "en-US", "android", "zh-hans", R"({"channel":"tg"})", 0};
      DualHeaderProbe::Spec spec_b{hdr_dir_b, td::LoginPlatform::Ios, 20002, "iPhone 15 Pro", "18.2",
                                   "11.5", "ja-JP", "ios", "en", R"({"channel":"ios"})", 0};
      td::create_actor<DualHeaderProbe>("DualHeaderProbe", std::move(spec_a), std::move(spec_b), &hdr_a, &hdr_b,
                                        &plat_a, &plat_b, &done)
          .release();
    }
    scheduler.start();
    while (scheduler.run_main(1)) {
    }
    scheduler.finish();
    td::clear_thread_locals();
    ASSERT_TRUE(done);

    ASSERT_TRUE(plat_a == td::LoginPlatform::Android);
    ASSERT_EQ(20001, hdr_a.api_id);
    ASSERT_EQ("Pixel 8 Pro", hdr_a.device_model);
    ASSERT_EQ("SDK 34", hdr_a.system_version);
    ASSERT_EQ("11.7.0", hdr_a.app_version);
    ASSERT_EQ("en-US", hdr_a.system_lang_code);
    ASSERT_EQ("android", hdr_a.lang_pack);
    ASSERT_EQ("zh-hans", hdr_a.lang_code);
    ASSERT_EQ("tg", hdr_a.params_channel);
    ASSERT_TRUE(hdr_a.has_tz_offset);
    ASSERT_EQ(0.0, hdr_a.tz_offset);

    ASSERT_TRUE(plat_b == td::LoginPlatform::Ios);
    ASSERT_EQ(20002, hdr_b.api_id);
    ASSERT_EQ("iPhone 15 Pro", hdr_b.device_model);
    ASSERT_EQ("18.2", hdr_b.system_version);
    ASSERT_EQ("11.5", hdr_b.app_version);
    ASSERT_EQ("ja-JP", hdr_b.system_lang_code);
    ASSERT_EQ("ios", hdr_b.lang_pack);
    ASSERT_EQ("en", hdr_b.lang_code);
    ASSERT_EQ("ios", hdr_b.params_channel);
    ASSERT_TRUE(hdr_b.has_tz_offset);
    ASSERT_EQ(0.0, hdr_b.tz_offset);

    td::rmrf(hdr_dir_a).ensure();
    td::rmrf(hdr_dir_b).ensure();
  }

  td::rmrf(dir_android).ensure();
  td::rmrf(dir_ios).ensure();
  td::rmrf(dir_native).ensure();
}

TEST(Patch, MobileFirebaseChallengeDoesNotDegradeToSms) {
  auto make_firebase_sent_code = [](td::string sn_nonce, td::int64 pi_project, td::string pi_nonce, td::string receipt,
                                    td::int32 push_timeout, td::int32 length) {
    auto type = td::telegram_api::make_object<td::telegram_api::auth_sentCodeTypeFirebaseSms>();
    if (!sn_nonce.empty()) {
      type->nonce_ = td::BufferSlice(sn_nonce);
    }
    if (!pi_nonce.empty()) {
      type->play_integrity_project_id_ = pi_project;
      type->play_integrity_nonce_ = td::BufferSlice(pi_nonce);
    }
    if (!receipt.empty()) {
      type->receipt_ = std::move(receipt);
      type->push_timeout_ = push_timeout;
    }
    type->length_ = length;
    auto sent = td::telegram_api::make_object<td::telegram_api::auth_sentCode>();
    sent->type_ = std::move(type);
    sent->phone_code_hash_ = "hash-1";
    sent->timeout_ = 60;
    return sent;
  };

  // 1) Android Play Integrity challenge on Linux/macOS host
  {
    td::SendCodeHelper helper;
    // Raw bytes 0x01, 0x02, 0x03, 0xfe, 0xff => RFC 4648 base64url without '=' padding: "AQID_v8"
    auto status = helper.on_sent_code(make_firebase_sent_code("", 987654321LL, td::string("\x01\x02\x03\xfe\xff", 5),
                                                              "", 0, 5),
                                      td::LoginPlatform::Android);
    ASSERT_TRUE(status.is_ok());
    auto info = helper.get_authentication_code_info_object();
    ASSERT_EQ(td::td_api::authenticationCodeTypeFirebaseAndroid::ID, info->type_->get_id());
    auto *fb = static_cast<const td::td_api::authenticationCodeTypeFirebaseAndroid *>(info->type_.get());
    ASSERT_EQ(td::td_api::firebaseDeviceVerificationParametersPlayIntegrity::ID,
              fb->device_verification_parameters_->get_id());
    auto *pi = static_cast<const td::td_api::firebaseDeviceVerificationParametersPlayIntegrity *>(
        fb->device_verification_parameters_.get());
    ASSERT_EQ("AQID_v8", pi->nonce_);
    ASSERT_EQ(987654321LL, pi->cloud_project_number_);

    auto r_req = helper.request_firebase_sms("pi-token-1", td::LoginPlatform::Android);
    ASSERT_TRUE(r_req.is_ok());
    ASSERT_EQ("pi-token-1", r_req.ok().play_integrity_token_);
    ASSERT_EQ("", r_req.ok().safety_net_token_);
    ASSERT_EQ("", r_req.ok().ios_push_secret_);

    // Wrong platform continuation must fail explicitly instead of emitting an empty-token RPC.
    auto r_wrong = helper.request_firebase_sms("pi-token-1", td::LoginPlatform::Ios);
    ASSERT_TRUE(r_wrong.is_error());
    ASSERT_EQ(400, r_wrong.error().code());
  }

  // 2) Android SafetyNet challenge
  {
    td::SendCodeHelper helper;
    auto status = helper.on_sent_code(make_firebase_sent_code("sn-raw-nonce", 0, "", "", 0, 5),
                                      td::LoginPlatform::Android);
    ASSERT_TRUE(status.is_ok());
    auto info = helper.get_authentication_code_info_object();
    ASSERT_EQ(td::td_api::authenticationCodeTypeFirebaseAndroid::ID, info->type_->get_id());
    auto *fb = static_cast<const td::td_api::authenticationCodeTypeFirebaseAndroid *>(info->type_.get());
    ASSERT_EQ(td::td_api::firebaseDeviceVerificationParametersSafetyNet::ID,
              fb->device_verification_parameters_->get_id());
    auto r_req = helper.request_firebase_sms("sn-token-1", td::LoginPlatform::Android);
    ASSERT_TRUE(r_req.is_ok());
    ASSERT_EQ("sn-token-1", r_req.ok().safety_net_token_);
    ASSERT_EQ("", r_req.ok().play_integrity_token_);
    ASSERT_EQ("", r_req.ok().ios_push_secret_);
  }

  // 3) Android receiving iOS receipt or unknown/empty Firebase challenge MUST fail, NOT degrade to SMS
  {
    td::SendCodeHelper helper;
    auto wrong_platform = helper.on_sent_code(make_firebase_sent_code("", 0, "", "ios-receipt", 30, 5),
                                              td::LoginPlatform::Android);
    ASSERT_TRUE(wrong_platform.is_error());
    ASSERT_EQ(400, wrong_platform.error().code());

    auto unknown_empty = helper.on_sent_code(make_firebase_sent_code("", 0, "", "", 0, 5),
                                             td::LoginPlatform::Android);
    ASSERT_TRUE(unknown_empty.is_error());
    ASSERT_EQ(400, unknown_empty.error().code());
  }

  // 4) iOS Firebase receipt challenge + non-degradation on Android/unknown challenges
  {
    td::SendCodeHelper helper;
    auto status = helper.on_sent_code(make_firebase_sent_code("", 0, "", "ios-receipt-42", 45, 6),
                                      td::LoginPlatform::Ios);
    ASSERT_TRUE(status.is_ok());
    auto info = helper.get_authentication_code_info_object();
    ASSERT_EQ(td::td_api::authenticationCodeTypeFirebaseIos::ID, info->type_->get_id());
    auto *fb = static_cast<const td::td_api::authenticationCodeTypeFirebaseIos *>(info->type_.get());
    ASSERT_EQ("ios-receipt-42", fb->receipt_);
    ASSERT_EQ(45, fb->push_timeout_);
    ASSERT_EQ(6, fb->length_);

    auto r_req = helper.request_firebase_sms("ios-secret-42", td::LoginPlatform::Ios);
    ASSERT_TRUE(r_req.is_ok());
    ASSERT_EQ("ios-secret-42", r_req.ok().ios_push_secret_);
    ASSERT_EQ("", r_req.ok().play_integrity_token_);
    ASSERT_EQ("", r_req.ok().safety_net_token_);

    auto wrong_platform = helper.on_sent_code(make_firebase_sent_code("", 123, "abc", "", 0, 5),
                                              td::LoginPlatform::Ios);
    ASSERT_TRUE(wrong_platform.is_error());
    ASSERT_EQ(400, wrong_platform.error().code());

    auto unknown_empty = helper.on_sent_code(make_firebase_sent_code("", 0, "", "", 0, 5), td::LoginPlatform::Ios);
    ASSERT_TRUE(unknown_empty.is_error());
    ASSERT_EQ(400, unknown_empty.error().code());
  }

  // 5) Native preserves upstream behavior (empty Firebase falls back to Sms)
  {
    td::SendCodeHelper helper;
    auto status = helper.on_sent_code(make_firebase_sent_code("", 0, "", "", 0, 5), td::LoginPlatform::Native);
    ASSERT_TRUE(status.is_ok());
    auto info = helper.get_authentication_code_info_object();
    ASSERT_EQ(td::td_api::authenticationCodeTypeSms::ID, info->type_->get_id());
  }
}

TEST(Patch, ProxyInitFailurePreventsDirectFallbackAndUtcReopen) {
  auto dir = td::mkdtemp(td::CSlice(), "tdpatch-proxy-").move_as_ok();
  {
    td::ClientManager manager;

    // 1) Invalid proxy queued before setTdlibParameters while networkTypeNone blocks outbound traffic.
    auto cid1 = manager.create_client_id(td::ClientManager::LoginPlatform::Android);
    manager.send(cid1, 1,
                 td::td_api::make_object<td::td_api::setNetworkType>(
                     td::td_api::make_object<td::td_api::networkTypeNone>()));
    manager.send(cid1, 2,
                 td::td_api::make_object<td::td_api::setOption>(
                     "utc_time_offset", td::td_api::make_object<td::td_api::optionValueInteger>(0)));
    manager.send(cid1, 3,
                 td::td_api::make_object<td::td_api::addProxy>(
                     td::td_api::make_object<td::td_api::proxy>(
                         "", 0, td::td_api::make_object<td::td_api::proxyTypeSocks5>("", "")),
                     true, ""));
    manager.send(cid1, 4, make_offline_params(dir, 12345, "Pixel 8", "SDK 34", "11.7.0", "en"));

    bool got_net_ok = false;
    bool got_utc_ok = false;
    bool got_proxy_err = false;
    bool got_params_ok = false;
    auto deadline = td::Timestamp::in(15.0);
    while ((!got_net_ok || !got_utc_ok || !got_proxy_err || !got_params_ok) && !deadline.is_in_past()) {
      auto resp = manager.receive(1.0);
      if (resp.client_id != cid1 || resp.object == nullptr) {
        continue;
      }
      if (resp.request_id == 1) {
        ASSERT_EQ(td::td_api::ok::ID, resp.object->get_id());
        got_net_ok = true;
      } else if (resp.request_id == 2) {
        ASSERT_EQ(td::td_api::ok::ID, resp.object->get_id());
        got_utc_ok = true;
      } else if (resp.request_id == 3) {
        ASSERT_EQ(td::td_api::error::ID, resp.object->get_id());
        ASSERT_EQ(400, static_cast<td::td_api::error *>(resp.object.get())->code_);
        got_proxy_err = true;
      } else if (resp.request_id == 4) {
        ASSERT_EQ(td::td_api::ok::ID, resp.object->get_id());
        got_params_ok = true;
      }
    }
    ASSERT_TRUE(got_net_ok && got_utc_ok && got_proxy_err && got_params_ok);

    manager.send(cid1, 5, td::td_api::make_object<td::td_api::getProxies>());
    bool got_proxies = false;
    deadline = td::Timestamp::in(10.0);
    while (!got_proxies && !deadline.is_in_past()) {
      auto resp = manager.receive(1.0);
      if (resp.client_id == cid1 && resp.request_id == 5 && resp.object != nullptr) {
        ASSERT_EQ(td::td_api::addedProxies::ID, resp.object->get_id());
        ASSERT_EQ(0u, static_cast<td::td_api::addedProxies *>(resp.object.get())->proxies_.size());
        got_proxies = true;
      }
    }
    ASSERT_TRUE(got_proxies);

    // Abort cleanly without enabling network or sending phone number.
    manager.send(cid1, 6, td::td_api::make_object<td::td_api::close>());
    bool closed1 = false;
    deadline = td::Timestamp::in(10.0);
    while (!closed1 && !deadline.is_in_past()) {
      auto resp = manager.receive(1.0);
      if (resp.client_id == cid1 && resp.request_id == 0 && resp.object != nullptr &&
          resp.object->get_id() == td::td_api::updateAuthorizationState::ID &&
          static_cast<td::td_api::updateAuthorizationState *>(resp.object.get())->authorization_state_->get_id() ==
              td::td_api::authorizationStateClosed::ID) {
        closed1 = true;
      }
    }
    ASSERT_TRUE(closed1);

    // 2) Reopen the same directory with valid fixed proxy and explicit utc_time_offset=0.
    auto cid2 = manager.create_client_id(td::ClientManager::LoginPlatform::Ios);
    manager.send(cid2, 11,
                 td::td_api::make_object<td::td_api::setNetworkType>(
                     td::td_api::make_object<td::td_api::networkTypeNone>()));
    manager.send(cid2, 12,
                 td::td_api::make_object<td::td_api::setOption>(
                     "utc_time_offset", td::td_api::make_object<td::td_api::optionValueInteger>(0)));
    manager.send(cid2, 13,
                 td::td_api::make_object<td::td_api::addProxy>(
                     td::td_api::make_object<td::td_api::proxy>(
                         "127.0.0.1", 1080, td::td_api::make_object<td::td_api::proxyTypeSocks5>("", "")),
                     true, ""));
    manager.send(cid2, 14, make_offline_params(dir, 12345, "iPhone 15", "18.2", "11.5", "en"));

    bool got_proxy_ok = false;
    bool got_params2_ok = false;
    deadline = td::Timestamp::in(15.0);
    while ((!got_proxy_ok || !got_params2_ok) && !deadline.is_in_past()) {
      auto resp = manager.receive(1.0);
      if (resp.client_id != cid2 || resp.object == nullptr) {
        continue;
      }
      if (resp.request_id == 13) {
        ASSERT_EQ(td::td_api::addedProxy::ID, resp.object->get_id());
        auto *added = static_cast<td::td_api::addedProxy *>(resp.object.get());
        ASSERT_TRUE(added->is_enabled_);
        ASSERT_EQ("127.0.0.1", added->proxy_->server_);
        ASSERT_EQ(1080, added->proxy_->port_);
        got_proxy_ok = true;
      } else if (resp.request_id == 14) {
        ASSERT_EQ(td::td_api::ok::ID, resp.object->get_id());
        got_params2_ok = true;
      }
    }
    ASSERT_TRUE(got_proxy_ok && got_params2_ok);

    manager.send(cid2, 15, td::td_api::make_object<td::td_api::getOption>("utc_time_offset"));
    manager.send(cid2, 16, td::td_api::make_object<td::td_api::getOption>("login_platform"));
    int verified = 0;
    deadline = td::Timestamp::in(10.0);
    while (verified < 2 && !deadline.is_in_past()) {
      auto resp = manager.receive(1.0);
      if (resp.client_id != cid2 || resp.object == nullptr) {
        continue;
      }
      if (resp.request_id == 15) {
        ASSERT_EQ(td::td_api::optionValueInteger::ID, resp.object->get_id());
        ASSERT_EQ(0, static_cast<td::td_api::optionValueInteger *>(resp.object.get())->value_);
        verified++;
      } else if (resp.request_id == 16) {
        ASSERT_EQ(td::td_api::optionValueString::ID, resp.object->get_id());
        ASSERT_EQ("ios", static_cast<td::td_api::optionValueString *>(resp.object.get())->value_);
        verified++;
      }
    }
    ASSERT_EQ(2, verified);

    manager.send(cid2, 17, td::td_api::make_object<td::td_api::close>());
    bool closed2 = false;
    deadline = td::Timestamp::in(10.0);
    while (!closed2 && !deadline.is_in_past()) {
      auto resp = manager.receive(1.0);
      if (resp.client_id == cid2 && resp.request_id == 0 && resp.object != nullptr &&
          resp.object->get_id() == td::td_api::updateAuthorizationState::ID &&
          static_cast<td::td_api::updateAuthorizationState *>(resp.object.get())->authorization_state_->get_id() ==
              td::td_api::authorizationStateClosed::ID) {
        closed2 = true;
      }
    }
    ASSERT_TRUE(closed2);
  }
  td::rmrf(dir).ensure();
}

TEST(Patch, BoundedMainSessionSnapshotEndToEnd) {
  auto dir = td::mkdtemp(td::CSlice(), "tdpatch-bsnap-").move_as_ok();
  td::string raw_key(256, '\0');
  for (size_t i = 0; i < raw_key.size(); i++) {
    raw_key[i] = static_cast<char>((i * 29 + 11) & 0xff);
  }
  {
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
    pmc.set("main_dc_id", "4");
    pmc.set("my_id", "777");
    td::mtproto::AuthKey auth_key(987654321ULL, td::string(raw_key));
    auth_key.set_auth_flag(true);
    pmc.set("auth4", td::serialize(auth_key));
    binlog->close().ensure();
  }

  {
    td::ClientManager manager;
    td::ClientManager::MainSessionSnapshot snapshot;

    // Invalid and inactive clients fail immediately with -1.
    ASSERT_EQ(-1, manager.start_main_session_snapshot(0));
    auto unauth_id = manager.create_client_id(td::ClientManager::LoginPlatform::Android);
    ASSERT_EQ(-1, manager.start_main_session_snapshot(unauth_id));

    // Active unauthorized client returns -2 via bounded start+wait API.
    manager.send(unauth_id, 1, td::td_api::make_object<td::td_api::getAuthorizationState>());
    bool got_unauth = false;
    auto deadline = td::Timestamp::in(10.0);
    while (!got_unauth && !deadline.is_in_past()) {
      auto resp = manager.receive(1.0);
      if (resp.client_id == unauth_id && resp.request_id == 1) {
        got_unauth = true;
      }
    }
    ASSERT_TRUE(got_unauth);
    auto unauth_req = manager.start_main_session_snapshot(unauth_id);
    ASSERT_TRUE(unauth_req > 0);
    ASSERT_EQ(-2, manager.wait_main_session_snapshot(unauth_req, 5000, snapshot));
    manager.send(unauth_id, 2, td::td_api::make_object<td::td_api::close>());

    // Authorized client reaches Ready, reads snapshot before Close, and respects cancel.
    auto client_id = manager.create_client_id(td::ClientManager::LoginPlatform::Ios);
    manager.send(client_id, 10,
                 td::td_api::make_object<td::td_api::setNetworkType>(
                     td::td_api::make_object<td::td_api::networkTypeNone>()));
    manager.send(client_id, 11, make_offline_params(dir, 12345, "iPhone 15", "18.2", "11.5", "en"));

    bool ready = false;
    bool unauth_closed = false;
    deadline = td::Timestamp::in(10.0);
    while ((!ready || !unauth_closed) && !deadline.is_in_past()) {
      auto resp = manager.receive(1.0);
      if (resp.object == nullptr || resp.request_id != 0 ||
          resp.object->get_id() != td::td_api::updateAuthorizationState::ID) {
        continue;
      }
      auto state_id = static_cast<td::td_api::updateAuthorizationState *>(resp.object.get())
                          ->authorization_state_->get_id();
      if (resp.client_id == client_id && state_id == td::td_api::authorizationStateReady::ID) {
        ready = true;
      } else if (resp.client_id == unauth_id && state_id == td::td_api::authorizationStateClosed::ID) {
        unauth_closed = true;
      }
    }
    ASSERT_TRUE(ready);
    ASSERT_TRUE(unauth_closed);

    auto ok_req = manager.start_main_session_snapshot(client_id);
    ASSERT_TRUE(ok_req > 0);
    ASSERT_EQ(0, manager.wait_main_session_snapshot(ok_req, 5000, snapshot));
    ASSERT_EQ(4, snapshot.main_dc_id);
    ASSERT_TRUE(!snapshot.is_test_dc);
    ASSERT_EQ(777, snapshot.my_id);
    ASSERT_EQ(raw_key, td::Slice(snapshot.auth_key.data(), snapshot.auth_key.size()));

    // Canceling before wait yields -5 (CANCELED) and leaves output auth_key zeroed.
    td::ClientManager::MainSessionSnapshot canceled_snap;
    canceled_snap.auth_key.fill(0xAA);
    auto cancel_req = manager.start_main_session_snapshot(client_id);
    ASSERT_TRUE(cancel_req > 0);
    manager.cancel_main_session_snapshot(cancel_req);
    ASSERT_EQ(-5, manager.wait_main_session_snapshot(cancel_req, 5000, canceled_snap));
    for (auto b : canceled_snap.auth_key) {
      ASSERT_EQ(0, b);
    }
    // Calling cancel after wait consumed the request is a safe no-op.
    manager.cancel_main_session_snapshot(cancel_req);

    // Close and confirm post-close snapshot fails with -1.
    manager.send(client_id, 12, td::td_api::make_object<td::td_api::close>());
    bool closed = false;
    deadline = td::Timestamp::in(10.0);
    while (!closed && !deadline.is_in_past()) {
      auto resp = manager.receive(1.0);
      if (resp.client_id == client_id && resp.request_id == 0 && resp.object != nullptr &&
          resp.object->get_id() == td::td_api::updateAuthorizationState::ID &&
          static_cast<td::td_api::updateAuthorizationState *>(resp.object.get())->authorization_state_->get_id() ==
              td::td_api::authorizationStateClosed::ID) {
        closed = true;
      }
    }
    ASSERT_TRUE(closed);
    ASSERT_EQ(-1, manager.start_main_session_snapshot(client_id));
  }
  td::rmrf(dir).ensure();
}

TEST(Patch, BoundedMainSessionSnapshotTimeoutCancelAndKeyScrub) {
  td::MainSessionSnapshotWaiter waiter;

  // 1) Timeout returns -4 within bounded time, and late completion scrubs 256-byte auth_key.
  {
    auto req = waiter.create_request();
    td::ClientManager::MainSessionSnapshot out;
    out.auth_key.fill(0x55);
    auto started = std::chrono::steady_clock::now();
    int code = waiter.wait(req.first, 25, out);
    auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
    ASSERT_EQ(td::MainSessionSnapshotWaiter::CODE_TIMEOUT, code);
    ASSERT_TRUE(elapsed_ms < 2000);
    for (auto b : out.auth_key) {
      ASSERT_EQ(0, b);
    }

    // Late completion with sensitive key material must not retain key bytes in waiter state.
    td::ClientManager::MainSessionSnapshot late;
    late.main_dc_id = 2;
    late.my_id = 99;
    late.auth_key.fill(0xCC);
    req.second.set_value(std::move(late));
    ASSERT_EQ(0u, waiter.pending_count());
    ASSERT_EQ(1u, waiter.scrubbed_key_count());
  }

  // 2) Cancel from another thread wakes a long-timeout waiter promptly with -5.
  {
    auto req = waiter.create_request();
    std::atomic<int> wait_code{0};
    std::atomic<bool> waiter_entered{false};
    auto started = std::chrono::steady_clock::now();
    td::thread t([&] {
      td::ClientManager::MainSessionSnapshot out;
      waiter_entered.store(true, std::memory_order_release);
      wait_code.store(waiter.wait(req.first, 30000, out), std::memory_order_release);
      for (auto b : out.auth_key) {
        ASSERT_EQ(0, b);
      }
    });
    while (!waiter_entered.load(std::memory_order_acquire)) {
      std::this_thread::yield();
    }
    // Cancel works deterministically whether it wins before or during cv.wait_for.
    waiter.cancel(req.first);
    t.join();
    auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
    ASSERT_EQ(td::MainSessionSnapshotWaiter::CODE_CANCELED, wait_code.load(std::memory_order_acquire));
    ASSERT_TRUE(elapsed_ms < 2000);

    // Late completion after cancel is scrubbed and dropped safely.
    td::ClientManager::MainSessionSnapshot late;
    late.auth_key.fill(0xEE);
    req.second.set_value(std::move(late));
    waiter.cancel(req.first);  // duplicate cancel after completion is safe
    ASSERT_EQ(0u, waiter.pending_count());
    ASSERT_EQ(2u, waiter.scrubbed_key_count());
  }

  // 3) Zero and negative timeout never block indefinitely.
  {
    auto req0 = waiter.create_request();
    td::ClientManager::MainSessionSnapshot out;
    ASSERT_EQ(td::MainSessionSnapshotWaiter::CODE_TIMEOUT, waiter.wait(req0.first, 0, out));
    req0.second.set_error(td::Status::Error(404, "closed"));

    auto req_neg = waiter.create_request();
    ASSERT_EQ(td::MainSessionSnapshotWaiter::CODE_TIMEOUT, waiter.wait(req_neg.first, -50, out));
    req_neg.second.set_error(td::Status::Error(404, "closed"));

    // Unknown or already-consumed request ID returns -1.
    ASSERT_EQ(td::MainSessionSnapshotWaiter::CODE_UNAVAILABLE, waiter.wait(req_neg.first, 100, out));
    ASSERT_EQ(0u, waiter.pending_count());
  }
}
