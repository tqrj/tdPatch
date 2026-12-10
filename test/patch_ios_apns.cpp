#include "td/actor/ConcurrentScheduler.h"
#include "td/actor/actor.h"
#include "td/telegram/Global.h"
#include "td/telegram/LoginPlatform.h"
#include "td/telegram/SendCodeHelper.h"
#include "td/telegram/Td.h"
#include "td/telegram/TdCallback.h"
#include "td/telegram/net/NetQuery.h"
#include "td/telegram/net/NetQueryCreator.h"
#include "td/telegram/net/NetQueryDispatcher.h"
#include "td/telegram/telegram_api.h"
#include "td/utils/misc.h"
#include "td/utils/port/path.h"
#include "td/utils/port/thread_local.h"
#include "td/utils/tests.h"
#include "td/utils/tl_helpers.h"
#include "td/utils/tl_parsers.h"

#include <utility>
#include <vector>

namespace {

td::td_api::object_ptr<td::td_api::setTdlibParameters> make_ios_offline_params(const td::string &dir,
                                                                               td::int32 api_id,
                                                                               const td::string &api_hash,
                                                                               const td::string &device_model,
                                                                               const td::string &system_version,
                                                                               const td::string &app_version,
                                                                               const td::string &sys_lang) {
  auto parameters = td::td_api::make_object<td::td_api::setTdlibParameters>();
  parameters->database_directory_ = dir;
  parameters->files_directory_ = dir;
  parameters->api_id_ = api_id;
  parameters->api_hash_ = api_hash;
  parameters->device_model_ = device_model;
  parameters->system_version_ = system_version;
  parameters->application_version_ = app_version;
  parameters->system_language_code_ = sys_lang;
  return parameters;
}

struct IosCapturedQueryResult {
  td::uint64 query_id = 0;
  bool is_error = false;
  td::int32 error_code = 0;
  td::string error_message;
  bool has_verification_prefix = false;
  td::string raw_query;
};

struct IosCapturedVerificationUpdate {
  td::int64 verification_id = 0;
  td::string nonce;
  td::int64 cloud_project_number = 0;
};

class IosQueryResultCollector final : public td::NetQueryCallback {
 public:
  explicit IosQueryResultCollector(std::function<void(IosCapturedQueryResult)> on_done)
      : on_done_(std::move(on_done)) {
  }

  void on_result(td::NetQueryPtr query) final {
    IosCapturedQueryResult res;
    res.query_id = query->id();
    res.is_error = query->is_error();
    if (query->is_error()) {
      res.error_code = query->error().code();
      res.error_message = query->error().message().str();
    }
    res.has_verification_prefix = query->has_verification_prefix();
    res.raw_query = query->query().as_slice().str();
    on_done_(std::move(res));
  }

 private:
  std::function<void(IosCapturedQueryResult)> on_done_;
};

td::NetQueryPtr make_offline_ios_send_code_query(const td::string &phone, const td::string &device_token,
                                                 bool is_app_sandbox, const td::string &err_message,
                                                 td::string *orig_payload_out, td::uint64 *orig_id_out) {
  auto code_settings = td::telegram_api::make_object<td::telegram_api::codeSettings>(
      td::telegram_api::codeSettings::APP_SANDBOX_MASK, false, false, false, false, true, false,
      std::vector<td::BufferSlice>{}, device_token, is_app_sandbox);
  auto query = td::G()->net_query_creator().create_unauth(
      td::telegram_api::auth_sendCode(phone, 8, "7245de8e747a0d6fbe11f7cc14fcc0bb", std::move(code_settings)));
  // Setting dispatch_ttl_=0 forces NetQueryDispatcher to return the resent query directly to our callback
  // without initializing any DC or touching the network.
  query->dispatch_ttl_ = 0;
  if (orig_payload_out != nullptr) {
    *orig_payload_out = query->query().as_slice().str();
  }
  if (orig_id_out != nullptr) {
    *orig_id_out = query->id();
  }
  query->set_error(td::Status::Error(403, err_message));
  return query;
}

class IosApnsVerifyProbe final : public td::Actor {
 public:
  enum class Mode {
    RecoverApnsSecret,
    EmptyTokenUnknownIdAndMalformed,
    CloseWhileSuspended,
  };

  struct Outcome {
    bool completed = false;
    std::vector<IosCapturedVerificationUpdate> updates;
    std::vector<IosCapturedQueryResult> query_results;
    td::string orig_payload;
    td::uint64 orig_query_id = 0;
    bool set_token_ok = false;
    td::int32 reuse_err_code = 0;
    td::string reuse_err_msg;
    td::int32 unknown_err_code = 0;
    td::string unknown_err_msg;
  };

  IosApnsVerifyProbe(td::string dir, Mode mode, Outcome *out) : dir_(std::move(dir)), mode_(mode), out_(out) {
  }

  void on_init_ok() {
    if (mode_ == Mode::RecoverApnsSecret) {
      // Exact frozen contract vector from testdata/contracts/ios_push_secret/tdlib_apns_verify_path.json:
      dispatch_ios_403("APNS_VERIFY_CHECK_SYNTH_RAW_UTF8_NONCE_0002");
    } else if (mode_ == Mode::EmptyTokenUnknownIdAndMalformed) {
      // 1) Unknown verification ID must fail explicitly with 400 Verification not found.
      td::send_closure(td_, &td::Td::request, 20,
                       td::td_api::make_object<td::td_api::setApplicationVerificationToken>(88888, "secret"));
      // 2) Malformed APNS_VERIFY_CHECK_ payloads (empty nonce, invalid UTF-8) must fail with 400 Invalid verification nonce.
      dispatch_ios_403("APNS_VERIFY_CHECK_");
      dispatch_ios_403(td::string("APNS_VERIFY_CHECK_\xff\xfe", 20));
      // 3) Valid APNS challenge that we abort via empty token -> original query fails with 400 VERIFICATION_FAILED.
      dispatch_ios_403("APNS_VERIFY_CHECK_SYNTH_ABORT_NONCE_001");
    } else if (mode_ == Mode::CloseWhileSuspended) {
      dispatch_ios_403("APNS_VERIFY_CHECK_SYNTH_CLOSE_NONCE_001");
    }
  }

  void on_verification_update(IosCapturedVerificationUpdate upd) {
    out_->updates.push_back(upd);
    if (mode_ == Mode::RecoverApnsSecret) {
      // Original query must still be suspended before verify_secret is submitted.
      ASSERT_EQ(0u, out_->query_results.size());
      td::send_closure(td_, &td::Td::request, 10,
                       td::td_api::make_object<td::td_api::setApplicationVerificationToken>(
                           upd.verification_id, "SYNTH_APNS_VERIFY_SECRET_0002"));
      // Reusing the same verification_id must fail explicitly with 400 Verification not found.
      td::send_closure(td_, &td::Td::request, 11,
                       td::td_api::make_object<td::td_api::setApplicationVerificationToken>(
                           upd.verification_id, "SYNTH_DUPLICATE_APNS_SECRET"));
    } else if (mode_ == Mode::EmptyTokenUnknownIdAndMalformed) {
      td::send_closure(td_, &td::Td::request, 21,
                       td::td_api::make_object<td::td_api::setApplicationVerificationToken>(upd.verification_id, ""));
    } else if (mode_ == Mode::CloseWhileSuspended) {
      ASSERT_EQ(0u, out_->query_results.size());
      request_close();
    }
  }

  void on_query_result(IosCapturedQueryResult res) {
    out_->query_results.push_back(std::move(res));
    maybe_finish();
  }

  void on_set_token_ok(td::uint64 req_id) {
    if (req_id == 10 || req_id == 21) {
      out_->set_token_ok = true;
    }
    maybe_finish();
  }

  void on_req_error(td::uint64 req_id, td::int32 code, td::string message) {
    if (req_id == 11) {
      out_->reuse_err_code = code;
      out_->reuse_err_msg = std::move(message);
    } else if (req_id == 20) {
      out_->unknown_err_code = code;
      out_->unknown_err_msg = std::move(message);
    } else {
      LOG(FATAL) << "Unexpected IosApnsVerifyProbe error id=" << req_id << " code=" << code << " msg=" << message;
    }
    maybe_finish();
  }

  void on_closed() {
    td_.reset();
  }

  void on_destroyed() {
    out_->completed = true;
    td::Scheduler::instance()->finish();
    stop();
  }

 private:
  class Callback final : public td::TdCallback {
   public:
    explicit Callback(td::ActorId<IosApnsVerifyProbe> owner) : owner_(owner) {
    }
    ~Callback() final {
      td::send_closure_later(owner_, &IosApnsVerifyProbe::on_destroyed);
    }
    void on_result(td::uint64 id, td::td_api::object_ptr<td::td_api::Object> result) final {
      if (id == 2) {
        td::send_closure_later(owner_, &IosApnsVerifyProbe::on_init_ok);
      } else if (id == 10 || id == 21) {
        ASSERT_EQ(td::td_api::ok::ID, result->get_id());
        td::send_closure_later(owner_, &IosApnsVerifyProbe::on_set_token_ok, id);
      } else if (id == 0 && result != nullptr) {
        if (result->get_id() == td::td_api::updateApplicationVerificationRequired::ID) {
          auto *u = static_cast<const td::td_api::updateApplicationVerificationRequired *>(result.get());
          IosCapturedVerificationUpdate upd;
          upd.verification_id = u->verification_id_;
          upd.nonce = u->nonce_;
          upd.cloud_project_number = u->cloud_project_number_;
          td::send_closure_later(owner_, &IosApnsVerifyProbe::on_verification_update, std::move(upd));
        } else if (result->get_id() == td::td_api::updateAuthorizationState::ID &&
                   static_cast<const td::td_api::updateAuthorizationState *>(result.get())
                           ->authorization_state_->get_id() == td::td_api::authorizationStateClosed::ID) {
          td::send_closure_later(owner_, &IosApnsVerifyProbe::on_closed);
        }
      }
    }
    void on_error(td::uint64 id, td::td_api::object_ptr<td::td_api::error> error) final {
      td::send_closure_later(owner_, &IosApnsVerifyProbe::on_req_error, id, error->code_, error->message_);
    }

   private:
    td::ActorId<IosApnsVerifyProbe> owner_;
  };

  void dispatch_ios_403(td::string err_msg) {
    auto owner = actor_id(this);
    auto *orig_payload = &out_->orig_payload;
    auto *orig_id = &out_->orig_query_id;
    auto collector = td::create_actor<IosQueryResultCollector>(
        "IosQueryResultCollector", [owner](IosCapturedQueryResult res) {
          td::send_closure_later(owner, &IosApnsVerifyProbe::on_query_result, std::move(res));
        });
    auto cb = td::ActorShared<td::NetQueryCallback>(std::move(collector));
    td::send_lambda(td_, [err_msg = std::move(err_msg), cb = std::move(cb), orig_payload, orig_id]() mutable {
      auto query = make_offline_ios_send_code_query("+15550100101", "SYNTH_APNS_DEVICE_TOKEN_0002", false, err_msg,
                                                    orig_payload, orig_id);
      td::G()->net_query_dispatcher().dispatch_with_callback(std::move(query), std::move(cb));
    });
  }

  void maybe_finish() {
    if (close_requested_) {
      return;
    }
    if (mode_ == Mode::RecoverApnsSecret) {
      if (out_->set_token_ok && out_->reuse_err_code != 0 && out_->query_results.size() == 1) {
        request_close();
      }
    } else if (mode_ == Mode::EmptyTokenUnknownIdAndMalformed) {
      if (out_->set_token_ok && out_->unknown_err_code != 0 && out_->query_results.size() == 3) {
        request_close();
      }
    }
  }

  void request_close() {
    if (close_requested_) {
      return;
    }
    close_requested_ = true;
    td::send_closure(td_, &td::Td::request, 99, td::td_api::make_object<td::td_api::close>());
  }

  void start_up() final {
    td::Td::Options opts;
    opts.login_platform = td::LoginPlatform::Ios;
    td_ = td::create_actor<td::Td>("IosApnsTd", td::make_unique<Callback>(actor_id(this)), std::move(opts));
    td::send_closure(td_, &td::Td::request, 1,
                     td::td_api::make_object<td::td_api::setNetworkType>(
                         td::td_api::make_object<td::td_api::networkTypeNone>()));
    td::send_closure(td_, &td::Td::request, 2,
                     make_ios_offline_params(dir_, 8, "7245de8e747a0d6fbe11f7cc14fcc0bb", "iPhone 15 Pro", "18.3.1",
                                             "13.5 (30500)", "en-US"));
    set_timeout_in(20);
  }

  void timeout_expired() final {
    LOG(FATAL) << "IosApnsVerifyProbe timed out";
  }

  td::string dir_;
  Mode mode_;
  Outcome *out_;
  bool close_requested_ = false;
  td::ActorOwn<td::Td> td_;
};

}  // namespace

TEST(Patch, IosFirebaseSmsContractAndZeroSubstitutionGuard) {
  // 1. Verify firebaseAuthenticationSettingsIos encoding for both production (is_app_sandbox=false) and sandbox (true).
  const td::string device_token = "SYNTH_APNS_DEVICE_TOKEN_0001_NOT_A_VERIFICATION_SECRET";
  for (bool is_sandbox : {false, true}) {
    td::SendCodeHelper helper;
    auto settings = td::td_api::make_object<td::td_api::phoneNumberAuthenticationSettings>();
    settings->firebase_authentication_settings_ =
        td::td_api::make_object<td::td_api::firebaseAuthenticationSettingsIos>(device_token, is_sandbox);
    auto send_req = helper.send_code("+15550100101", settings, 8, "7245de8e747a0d6fbe11f7cc14fcc0bb");
    ASSERT_TRUE(send_req.settings_ != nullptr);
    ASSERT_TRUE(send_req.settings_->allow_firebase_);
    ASSERT_TRUE((send_req.settings_->flags_ & td::telegram_api::codeSettings::APP_SANDBOX_MASK) != 0);
    ASSERT_EQ(device_token, send_req.settings_->token_);
    ASSERT_EQ(is_sandbox, send_req.settings_->app_sandbox_);
  }

  // 2. Exact frozen contract vector from testdata/contracts/ios_push_secret/tdlib_firebase_ios_path.json.
  td::SendCodeHelper helper;
  auto settings = td::td_api::make_object<td::td_api::phoneNumberAuthenticationSettings>();
  settings->firebase_authentication_settings_ =
      td::td_api::make_object<td::td_api::firebaseAuthenticationSettingsIos>(device_token, false);
  (void)helper.send_code("+15550100101", settings, 8, "7245de8e747a0d6fbe11f7cc14fcc0bb");

  auto type = td::telegram_api::make_object<td::telegram_api::auth_sentCodeTypeFirebaseSms>();
  type->receipt_ = "SYNTH_FIREBASE_RECEIPT_0001";
  type->push_timeout_ = 20;
  type->length_ = 5;

  auto sent = td::telegram_api::make_object<td::telegram_api::auth_sentCode>();
  sent->type_ = std::move(type);
  sent->phone_code_hash_ = "hash-ios-firebase-001";
  sent->timeout_ = 60;

  // Must preserve receipt, push_timeout, length AND auto-populate next_type=Sms on BOTH Linux and macOS!
  ASSERT_TRUE(helper.on_sent_code(std::move(sent), td::LoginPlatform::Ios).is_ok());
  auto info = helper.get_authentication_code_info_object();
  ASSERT_TRUE(info->type_ != nullptr);
  ASSERT_EQ(td::td_api::authenticationCodeTypeFirebaseIos::ID, info->type_->get_id());
  auto *fb_ios = static_cast<const td::td_api::authenticationCodeTypeFirebaseIos *>(info->type_.get());
  ASSERT_EQ("SYNTH_FIREBASE_RECEIPT_0001", fb_ios->receipt_);
  ASSERT_EQ(20, fb_ios->push_timeout_);
  ASSERT_EQ(5, fb_ios->length_);
  ASSERT_TRUE(info->next_type_ != nullptr);
  ASSERT_EQ(td::td_api::authenticationCodeTypeSms::ID, info->next_type_->get_id());

  // 3. Empty secret must be rejected explicitly on iOS.
  auto r_empty = helper.request_firebase_sms("", td::LoginPlatform::Ios);
  ASSERT_TRUE(r_empty.is_error());
  ASSERT_EQ(400, r_empty.error().code());

  // 4. Zero-Substitution Guard: passing the APNS device_token as ios_push_secret MUST be rejected!
  auto r_dev_tok = helper.request_firebase_sms(device_token, td::LoginPlatform::Ios);
  ASSERT_TRUE(r_dev_tok.is_error());
  ASSERT_EQ(400, r_dev_tok.error().code());

  // 5. Cross-platform guard: Android must reject FirebaseIos challenge.
  auto r_wrong_plat = helper.request_firebase_sms("SYNTH_IOS_PUSH_SECRET_0001", td::LoginPlatform::Android);
  ASSERT_TRUE(r_wrong_plat.is_error());
  ASSERT_EQ(400, r_wrong_plat.error().code());

  // 6. Valid ios_push_secret populates ONLY ios_push_secret_; Android fields stay empty.
  auto r_ok = helper.request_firebase_sms("SYNTH_IOS_PUSH_SECRET_0001", td::LoginPlatform::Ios);
  ASSERT_TRUE(r_ok.is_ok());
  ASSERT_EQ("SYNTH_IOS_PUSH_SECRET_0001", r_ok.ok().ios_push_secret_);
  ASSERT_EQ("", r_ok.ok().safety_net_token_);
  ASSERT_EQ("", r_ok.ok().play_integrity_token_);
  ASSERT_EQ("+15550100101", r_ok.ok().phone_number_);
  ASSERT_EQ("hash-ios-firebase-001", r_ok.ok().phone_code_hash_);

  // 7. Missing receipt (e.g. Android Play Integrity payload arriving on an iOS client) MUST error, NEVER degrade to Sms!
  td::SendCodeHelper ios_reject_helper;
  auto android_type = td::telegram_api::make_object<td::telegram_api::auth_sentCodeTypeFirebaseSms>();
  android_type->play_integrity_project_id_ = td::int64{760348033671};
  android_type->play_integrity_nonce_ = td::BufferSlice("raw-android-nonce-bytes");
  android_type->length_ = 5;
  auto wrong_sent = td::telegram_api::make_object<td::telegram_api::auth_sentCode>();
  wrong_sent->type_ = std::move(android_type);
  wrong_sent->phone_code_hash_ = "hash-wrong";
  wrong_sent->timeout_ = 60;
  auto r_mismatch = ios_reject_helper.on_sent_code(std::move(wrong_sent), td::LoginPlatform::Ios);
  ASSERT_TRUE(r_mismatch.is_error());
  ASSERT_EQ(400, r_mismatch.error().code());

  // 8. Non-Firebase (ordinary SMS) challenge must reject request_firebase_sms on iOS.
  td::SendCodeHelper sms_helper;
  td::int32 sms_len = 5;
  td::BufferSlice sms_buf(td::Slice(reinterpret_cast<const char *>(&sms_len), sizeof(sms_len)));
  td::TlBufferParser sms_parser(&sms_buf);
  auto sms_sent = td::telegram_api::make_object<td::telegram_api::auth_sentCode>();
  sms_sent->type_ = td::telegram_api::auth_sentCodeTypeSms::fetch(sms_parser);
  sms_sent->phone_code_hash_ = "hash-sms";
  sms_sent->timeout_ = 60;
  ASSERT_TRUE(sms_helper.on_sent_code(std::move(sms_sent), td::LoginPlatform::Ios).is_ok());
  auto r_inactive = sms_helper.request_firebase_sms("SYNTH_IOS_PUSH_SECRET_0001", td::LoginPlatform::Ios);
  ASSERT_TRUE(r_inactive.is_error());
  ASSERT_EQ(400, r_inactive.error().code());
}

TEST(Patch, IosApnsApplicationVerificationRecoveryAndPrefix) {
  auto dir = td::mkdtemp(td::CSlice(), "tdpatch-ios-apns-").move_as_ok();
  td::clear_thread_locals();
  IosApnsVerifyProbe::Outcome out;
  td::ConcurrentScheduler scheduler(0, 0);
  {
    auto guard = scheduler.get_main_guard();
    td::create_actor<IosApnsVerifyProbe>("IosApnsVerifyProbe", dir, IosApnsVerifyProbe::Mode::RecoverApnsSecret, &out)
        .release();
  }
  scheduler.start();
  while (scheduler.run_main(1)) {
  }
  scheduler.finish();
  td::clear_thread_locals();
  td::rmrf(dir).ensure();

  ASSERT_TRUE(out.completed);
  ASSERT_EQ(1u, out.updates.size());
  ASSERT_TRUE(out.updates[0].verification_id > 0);
  // Raw UTF-8 nonce preserved verbatim (NO hex decode, NO base64url re-encode) and cloud_project_number == 0!
  ASSERT_EQ("SYNTH_RAW_UTF8_NONCE_0002", out.updates[0].nonce);
  ASSERT_EQ(td::int64{0}, out.updates[0].cloud_project_number);

  ASSERT_TRUE(out.set_token_ok);
  ASSERT_EQ(400, out.reuse_err_code);
  ASSERT_EQ("Verification not found", out.reuse_err_msg);

  ASSERT_EQ(1u, out.query_results.size());
  const auto &res = out.query_results[0];
  ASSERT_EQ(out.orig_query_id, res.query_id);
  ASSERT_TRUE(res.has_verification_prefix);
  ASSERT_TRUE(res.is_error);
  ASSERT_EQ("DispatchTtlError", res.error_message);

  // Verify exact serialized invokeWithApnsSecretPrefix#0dae54f8(nonce, secret) + original auth_sendCode payload!
  td::TlParser parser(res.raw_query);
  ASSERT_EQ(td::telegram_api::invokeWithApnsSecretPrefix::ID, parser.fetch_int());
  ASSERT_EQ("SYNTH_RAW_UTF8_NONCE_0002", parser.fetch_string<td::string>());
  ASSERT_EQ("SYNTH_APNS_VERIFY_SECRET_0002", parser.fetch_string<td::string>());
  auto remaining = parser.fetch_string_raw<td::string>(out.orig_payload.size());
  ASSERT_EQ(out.orig_payload, remaining);
  parser.fetch_end();
  ASSERT_TRUE(parser.get_error() == nullptr);
}

TEST(Patch, IosApnsApplicationVerificationEmptyTokenUnknownIdAndMalformed) {
  auto dir = td::mkdtemp(td::CSlice(), "tdpatch-ios-apns-err-").move_as_ok();
  td::clear_thread_locals();
  IosApnsVerifyProbe::Outcome out;
  td::ConcurrentScheduler scheduler(0, 0);
  {
    auto guard = scheduler.get_main_guard();
    td::create_actor<IosApnsVerifyProbe>("IosApnsErrProbe", dir,
                                         IosApnsVerifyProbe::Mode::EmptyTokenUnknownIdAndMalformed, &out)
        .release();
  }
  scheduler.start();
  while (scheduler.run_main(1)) {
  }
  scheduler.finish();
  td::clear_thread_locals();
  td::rmrf(dir).ensure();

  ASSERT_TRUE(out.completed);
  // Only the 1 valid challenge should emit an update; empty & non-UTF8 nonces emit zero updates.
  ASSERT_EQ(1u, out.updates.size());
  ASSERT_EQ("SYNTH_ABORT_NONCE_001", out.updates[0].nonce);
  ASSERT_EQ(td::int64{0}, out.updates[0].cloud_project_number);
  ASSERT_EQ(400, out.unknown_err_code);
  ASSERT_EQ("Verification not found", out.unknown_err_msg);
  ASSERT_TRUE(out.set_token_ok);
  ASSERT_EQ(3u, out.query_results.size());

  int invalid_nonce_count = 0;
  int verification_failed_count = 0;
  for (const auto &res : out.query_results) {
    ASSERT_TRUE(res.is_error);
    ASSERT_TRUE(!res.has_verification_prefix);
    ASSERT_EQ(400, res.error_code);
    if (res.error_message == "Invalid verification nonce") {
      invalid_nonce_count++;
    } else if (res.error_message == "VERIFICATION_FAILED") {
      verification_failed_count++;
    } else {
      LOG(FATAL) << "Unexpected error message: " << res.error_message;
    }
  }
  ASSERT_EQ(2, invalid_nonce_count);
  ASSERT_EQ(1, verification_failed_count);
}

TEST(Patch, IosApnsApplicationVerificationCloseAbortsSuspendedQuery) {
  auto dir = td::mkdtemp(td::CSlice(), "tdpatch-ios-apns-close-").move_as_ok();
  td::clear_thread_locals();
  IosApnsVerifyProbe::Outcome out;
  td::ConcurrentScheduler scheduler(0, 0);
  {
    auto guard = scheduler.get_main_guard();
    td::create_actor<IosApnsVerifyProbe>("IosApnsCloseProbe", dir, IosApnsVerifyProbe::Mode::CloseWhileSuspended, &out)
        .release();
  }
  scheduler.start();
  while (scheduler.run_main(1)) {
  }
  scheduler.finish();
  td::clear_thread_locals();
  td::rmrf(dir).ensure();

  ASSERT_TRUE(out.completed);
  ASSERT_EQ(1u, out.updates.size());
  ASSERT_EQ(1u, out.query_results.size());
  ASSERT_TRUE(out.query_results[0].is_error);
  ASSERT_EQ(500, out.query_results[0].error_code);
  ASSERT_EQ("Request aborted", out.query_results[0].error_message);
  ASSERT_TRUE(!out.query_results[0].has_verification_prefix);
}
