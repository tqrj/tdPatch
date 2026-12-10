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
#include "td/utils/tl_parsers.h"

#include <utility>
#include <vector>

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
  parameters->api_hash_ = "014b35b6184100b085b0d0572f9b5103";
  parameters->device_model_ = device_model;
  parameters->system_version_ = system_version;
  parameters->application_version_ = app_version;
  parameters->system_language_code_ = sys_lang;
  return parameters;
}

struct CapturedQueryResult {
  td::uint64 query_id = 0;
  bool is_error = false;
  td::int32 error_code = 0;
  td::string error_message;
  bool has_verification_prefix = false;
  td::string raw_query;
};

struct CapturedVerificationUpdate {
  td::int64 verification_id = 0;
  td::string nonce;
  td::int64 cloud_project_number = 0;
};

class QueryResultCollector final : public td::NetQueryCallback {
 public:
  explicit QueryResultCollector(std::function<void(CapturedQueryResult)> on_done) : on_done_(std::move(on_done)) {
  }

  void on_result(td::NetQueryPtr query) final {
    CapturedQueryResult res;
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
  std::function<void(CapturedQueryResult)> on_done_;
};

td::NetQueryPtr make_offline_send_code_query(const td::string &phone, const td::string &err_message,
                                             td::string *orig_payload_out, td::uint64 *orig_id_out) {
  auto code_settings = td::telegram_api::make_object<td::telegram_api::codeSettings>(
      0, false, false, false, false, true, false, std::vector<td::BufferSlice>{}, "", false);
  auto query = td::G()->net_query_creator().create_unauth(
      td::telegram_api::auth_sendCode(phone, 4, "014b35b6184100b085b0d0572f9b5103", std::move(code_settings)));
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

class AndroidIntegrityProbe final : public td::Actor {
 public:
  enum class Mode {
    RecoverPlayIntegrity,
    EmptyTokenAndUnknownIdAndMalformed,
    CloseWhileSuspended,
  };

  struct Outcome {
    bool completed = false;
    std::vector<CapturedVerificationUpdate> updates;
    std::vector<CapturedQueryResult> query_results;
    td::string orig_payload;
    td::uint64 orig_query_id = 0;
    bool set_token_ok = false;
    td::int32 reuse_err_code = 0;
    td::string reuse_err_msg;
    td::int32 unknown_err_code = 0;
    td::string unknown_err_msg;
  };

  AndroidIntegrityProbe(td::string dir, Mode mode, Outcome *out) : dir_(std::move(dir)), mode_(mode), out_(out) {
  }

  void on_init_ok() {
    if (mode_ == Mode::RecoverPlayIntegrity) {
      dispatch_android_403(
          "INTEGRITY_CHECK_CLASSIC_760348033671_a1b2c3d4e5f60718293a4b5c6d7e8f90f1e2d3c4b5a69788");
    } else if (mode_ == Mode::EmptyTokenAndUnknownIdAndMalformed) {
      // 1) Unknown verification ID must fail explicitly with 400.
      td::send_closure(td_, &td::Td::request, 20,
                       td::td_api::make_object<td::td_api::setApplicationVerificationToken>(99999, "tok"));
      // 2) Malformed INTEGRITY_CHECK_CLASSIC_ payloads must fail with 400 Invalid verification nonce without updates.
      dispatch_android_403("INTEGRITY_CHECK_CLASSIC_notanumber_aabbccdd");
      dispatch_android_403("INTEGRITY_CHECK_CLASSIC_0_aabbccdd");
      dispatch_android_403("INTEGRITY_CHECK_CLASSIC_760348033671_");
      dispatch_android_403("INTEGRITY_CHECK_CLASSIC_760348033671_zzzz");
      // 3) Valid challenge that we will answer with an empty token -> original query fails with 400 VERIFICATION_FAILED.
      dispatch_android_403(
          "INTEGRITY_CHECK_CLASSIC_760348033671_00112233445566778899aabbccddeeff");
    } else if (mode_ == Mode::CloseWhileSuspended) {
      dispatch_android_403(
          "INTEGRITY_CHECK_CLASSIC_760348033671_a1b2c3d4e5f60718293a4b5c6d7e8f90f1e2d3c4b5a69788");
    }
  }

  void on_verification_update(CapturedVerificationUpdate upd) {
    out_->updates.push_back(upd);
    if (mode_ == Mode::RecoverPlayIntegrity) {
      // Original query must still be suspended before token is submitted.
      ASSERT_EQ(0u, out_->query_results.size());
      td::send_closure(
          td_, &td::Td::request, 10,
          td::td_api::make_object<td::td_api::setApplicationVerificationToken>(
              upd.verification_id, "SYNTHETIC_CLASSIC_INTEGRITY_JWS"));
      // Reusing the same verification_id must fail explicitly with 400 Verification not found.
      td::send_closure(
          td_, &td::Td::request, 11,
          td::td_api::make_object<td::td_api::setApplicationVerificationToken>(
              upd.verification_id, "SYNTHETIC_DUPLICATE_TOKEN"));
    } else if (mode_ == Mode::EmptyTokenAndUnknownIdAndMalformed) {
      td::send_closure(td_, &td::Td::request, 21,
                       td::td_api::make_object<td::td_api::setApplicationVerificationToken>(upd.verification_id, ""));
    } else if (mode_ == Mode::CloseWhileSuspended) {
      ASSERT_EQ(0u, out_->query_results.size());
      request_close();
    }
  }

  void on_query_result(CapturedQueryResult res) {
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
      LOG(FATAL) << "Unexpected Td request error id=" << req_id << " code=" << code << " msg=" << message;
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
    explicit Callback(td::ActorId<AndroidIntegrityProbe> owner) : owner_(owner) {
    }
    ~Callback() final {
      td::send_closure_later(owner_, &AndroidIntegrityProbe::on_destroyed);
    }
    void on_result(td::uint64 id, td::td_api::object_ptr<td::td_api::Object> result) final {
      if (id == 2) {
        // Capture current Global context inside Td actor to dispatch test queries through real NetQueryDispatcher.
        td::send_closure_later(owner_, &AndroidIntegrityProbe::on_init_ok);
      } else if (id == 10 || id == 21) {
        ASSERT_EQ(td::td_api::ok::ID, result->get_id());
        td::send_closure_later(owner_, &AndroidIntegrityProbe::on_set_token_ok, id);
      } else if (id == 0 && result != nullptr) {
        if (result->get_id() == td::td_api::updateApplicationVerificationRequired::ID) {
          auto *u = static_cast<const td::td_api::updateApplicationVerificationRequired *>(result.get());
          CapturedVerificationUpdate upd;
          upd.verification_id = u->verification_id_;
          upd.nonce = u->nonce_;
          upd.cloud_project_number = u->cloud_project_number_;
          td::send_closure_later(owner_, &AndroidIntegrityProbe::on_verification_update, std::move(upd));
        } else if (result->get_id() == td::td_api::updateAuthorizationState::ID &&
                   static_cast<const td::td_api::updateAuthorizationState *>(result.get())
                           ->authorization_state_->get_id() == td::td_api::authorizationStateClosed::ID) {
          td::send_closure_later(owner_, &AndroidIntegrityProbe::on_closed);
        }
      }
    }
    void on_error(td::uint64 id, td::td_api::object_ptr<td::td_api::error> error) final {
      td::send_closure_later(owner_, &AndroidIntegrityProbe::on_req_error, id, error->code_, error->message_);
    }

   private:
    td::ActorId<AndroidIntegrityProbe> owner_;
  };

  void dispatch_android_403(td::string err_msg) {
    auto owner = actor_id(this);
    auto *orig_payload = &out_->orig_payload;
    auto *orig_id = &out_->orig_query_id;
    auto collector = td::create_actor<QueryResultCollector>(
        "QueryResultCollector",
        [owner](CapturedQueryResult res) { td::send_closure_later(owner, &AndroidIntegrityProbe::on_query_result, std::move(res)); });
    auto cb = td::ActorShared<td::NetQueryCallback>(std::move(collector));
    // Schedule inside Td's actor context so td::G() belongs to td_.
    td::send_lambda(td_, [err_msg = std::move(err_msg), cb = std::move(cb), orig_payload, orig_id]() mutable {
      auto query = make_offline_send_code_query("+15550000001", err_msg, orig_payload, orig_id);
      td::G()->net_query_dispatcher().dispatch_with_callback(std::move(query), std::move(cb));
    });
  }

  void maybe_finish() {
    if (close_requested_) {
      return;
    }
    if (mode_ == Mode::RecoverPlayIntegrity) {
      if (out_->set_token_ok && out_->reuse_err_code != 0 && out_->query_results.size() == 1) {
        request_close();
      }
    } else if (mode_ == Mode::EmptyTokenAndUnknownIdAndMalformed) {
      if (out_->set_token_ok && out_->unknown_err_code != 0 && out_->query_results.size() == 5) {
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
    opts.login_platform = td::LoginPlatform::Android;
    td_ = td::create_actor<td::Td>("AndroidIntegrityTd", td::make_unique<Callback>(actor_id(this)), std::move(opts));
    td::send_closure(td_, &td::Td::request, 1,
                     td::td_api::make_object<td::td_api::setNetworkType>(
                         td::td_api::make_object<td::td_api::networkTypeNone>()));
    td::send_closure(td_, &td::Td::request, 2,
                     make_offline_params(dir_, 4, "GooglePixel 9", "SDK 35", "13.4.4 (74071)", "en-us"));
    set_timeout_in(20);
  }

  void timeout_expired() final {
    LOG(FATAL) << "AndroidIntegrityProbe timed out";
  }

  td::string dir_;
  Mode mode_;
  Outcome *out_;
  bool close_requested_ = false;
  td::ActorOwn<td::Td> td_;
};

class CrossPlatformIsolationProbe final : public td::Actor {
 public:
  struct Outcome {
    bool completed = false;
    std::vector<CapturedVerificationUpdate> android_updates;
    std::vector<CapturedQueryResult> android_results;
    std::vector<CapturedVerificationUpdate> ios_updates;
    std::vector<CapturedQueryResult> ios_results;
    std::vector<CapturedVerificationUpdate> native_updates;
    std::vector<CapturedQueryResult> native_results;
    td::int32 native_set_token_err_code = 0;
    td::string native_set_token_err_msg;
    td::string android_orig_payload;
    td::string ios_orig_payload;
  };

  CrossPlatformIsolationProbe(td::string dir_android, td::string dir_ios, td::string dir_native, Outcome *out)
      : dir_android_(std::move(dir_android))
      , dir_ios_(std::move(dir_ios))
      , dir_native_(std::move(dir_native))
      , out_(out) {
  }

  void on_init_ok(int idx) {
    if (idx == 0) {
      // Android client: APNS_VERIFY_CHECK_ MUST NOT be intercepted; INTEGRITY_CHECK_CLASSIC_ MUST be intercepted.
      dispatch_403(td_android_, idx, "APNS_VERIFY_CHECK_wrong-platform-for-android", nullptr);
      dispatch_403(td_android_, idx,
                   "INTEGRITY_CHECK_CLASSIC_760348033671_a1b2c3d4e5f60718293a4b5c6d7e8f90f1e2d3c4b5a69788",
                   &out_->android_orig_payload);
    } else if (idx == 1) {
      // iOS client: INTEGRITY_CHECK_CLASSIC_ MUST NOT be intercepted; APNS_VERIFY_CHECK_ MUST be intercepted.
      dispatch_403(td_ios_, idx,
                   "INTEGRITY_CHECK_CLASSIC_760348033671_a1b2c3d4e5f60718293a4b5c6d7e8f90f1e2d3c4b5a69788", nullptr);
      dispatch_403(td_ios_, idx, "APNS_VERIFY_CHECK_ios-nonce-42", &out_->ios_orig_payload);
    } else {
      // Native client on Linux/macOS host: verifier stays disabled; 403 passes through and setApplicationVerificationToken fails.
      dispatch_403(td_native_, idx,
                   "INTEGRITY_CHECK_CLASSIC_760348033671_a1b2c3d4e5f60718293a4b5c6d7e8f90f1e2d3c4b5a69788", nullptr);
      td::send_closure(td_native_, &td::Td::request, 30,
                       td::td_api::make_object<td::td_api::setApplicationVerificationToken>(1, "tok"));
    }
  }

  void on_verification_update(int idx, CapturedVerificationUpdate upd) {
    if (idx == 0) {
      out_->android_updates.push_back(upd);
      td::send_closure(td_android_, &td::Td::request, 10,
                       td::td_api::make_object<td::td_api::setApplicationVerificationToken>(
                           upd.verification_id, "ANDROID_TOKEN_1"));
    } else if (idx == 1) {
      out_->ios_updates.push_back(upd);
      td::send_closure(td_ios_, &td::Td::request, 20,
                       td::td_api::make_object<td::td_api::setApplicationVerificationToken>(
                           upd.verification_id, "IOS_SECRET_1"));
    } else {
      out_->native_updates.push_back(upd);
    }
  }

  void on_query_result(int idx, CapturedQueryResult res) {
    if (idx == 0) {
      out_->android_results.push_back(std::move(res));
    } else if (idx == 1) {
      out_->ios_results.push_back(std::move(res));
    } else {
      out_->native_results.push_back(std::move(res));
    }
    maybe_close_all();
  }

  void on_req_error(int idx, td::uint64 req_id, td::int32 code, td::string message) {
    if (idx == 2 && req_id == 30) {
      out_->native_set_token_err_code = code;
      out_->native_set_token_err_msg = std::move(message);
      maybe_close_all();
      return;
    }
    LOG(FATAL) << "Unexpected CrossPlatformIsolationProbe error idx=" << idx << " id=" << req_id << " code=" << code
               << " msg=" << message;
  }

  void on_closed(int idx) {
    if (idx == 0) {
      td_android_.reset();
    } else if (idx == 1) {
      td_ios_.reset();
    } else {
      td_native_.reset();
    }
  }

  void on_destroyed() {
    if (++destroyed_ == 3) {
      out_->completed = true;
      td::Scheduler::instance()->finish();
      stop();
    }
  }

 private:
  class Callback final : public td::TdCallback {
   public:
    Callback(td::ActorId<CrossPlatformIsolationProbe> owner, int idx) : owner_(owner), idx_(idx) {
    }
    ~Callback() final {
      td::send_closure_later(owner_, &CrossPlatformIsolationProbe::on_destroyed);
    }
    void on_result(td::uint64 id, td::td_api::object_ptr<td::td_api::Object> result) final {
      if (id == 2) {
        td::send_closure_later(owner_, &CrossPlatformIsolationProbe::on_init_ok, idx_);
      } else if (id == 0 && result != nullptr) {
        if (result->get_id() == td::td_api::updateApplicationVerificationRequired::ID) {
          auto *u = static_cast<const td::td_api::updateApplicationVerificationRequired *>(result.get());
          CapturedVerificationUpdate upd{u->verification_id_, u->nonce_, u->cloud_project_number_};
          td::send_closure_later(owner_, &CrossPlatformIsolationProbe::on_verification_update, idx_, std::move(upd));
        } else if (result->get_id() == td::td_api::updateAuthorizationState::ID &&
                   static_cast<const td::td_api::updateAuthorizationState *>(result.get())
                           ->authorization_state_->get_id() == td::td_api::authorizationStateClosed::ID) {
          td::send_closure_later(owner_, &CrossPlatformIsolationProbe::on_closed, idx_);
        }
      }
    }
    void on_error(td::uint64 id, td::td_api::object_ptr<td::td_api::error> error) final {
      td::send_closure_later(owner_, &CrossPlatformIsolationProbe::on_req_error, idx_, id, error->code_,
                             error->message_);
    }

   private:
    td::ActorId<CrossPlatformIsolationProbe> owner_;
    int idx_;
  };

  void dispatch_403(td::ActorOwn<td::Td> &td_actor, int idx, td::string err_msg, td::string *orig_payload) {
    auto owner = actor_id(this);
    auto collector = td::create_actor<QueryResultCollector>(
        "CrossPlatCollector", [owner, idx](CapturedQueryResult res) {
          td::send_closure_later(owner, &CrossPlatformIsolationProbe::on_query_result, idx, std::move(res));
        });
    auto cb = td::ActorShared<td::NetQueryCallback>(std::move(collector));
    td::send_lambda(td_actor, [err_msg = std::move(err_msg), cb = std::move(cb), orig_payload]() mutable {
      auto query = make_offline_send_code_query("+15550000002", err_msg, orig_payload, nullptr);
      td::G()->net_query_dispatcher().dispatch_with_callback(std::move(query), std::move(cb));
    });
  }

  void maybe_close_all() {
    if (close_requested_) {
      return;
    }
    if (out_->android_results.size() == 2 && out_->ios_results.size() == 2 && out_->native_results.size() == 1 &&
        out_->native_set_token_err_code != 0) {
      close_requested_ = true;
      td::send_closure(td_android_, &td::Td::request, 99, td::td_api::make_object<td::td_api::close>());
      td::send_closure(td_ios_, &td::Td::request, 99, td::td_api::make_object<td::td_api::close>());
      td::send_closure(td_native_, &td::Td::request, 99, td::td_api::make_object<td::td_api::close>());
    }
  }

  void start_client(td::ActorOwn<td::Td> &td_actor, const td::string &dir, td::LoginPlatform platform, int idx) {
    td::Td::Options opts;
    opts.login_platform = platform;
    td_actor = td::create_actor<td::Td>("IsoTd", td::make_unique<Callback>(actor_id(this), idx), std::move(opts));
    td::send_closure(td_actor, &td::Td::request, 1,
                     td::td_api::make_object<td::td_api::setNetworkType>(
                         td::td_api::make_object<td::td_api::networkTypeNone>()));
    td::send_closure(td_actor, &td::Td::request, 2,
                     make_offline_params(dir, 4, "Device", "OS", "13.4.4 (74071)", "en"));
  }

  void start_up() final {
    start_client(td_android_, dir_android_, td::LoginPlatform::Android, 0);
    start_client(td_ios_, dir_ios_, td::LoginPlatform::Ios, 1);
    start_client(td_native_, dir_native_, td::LoginPlatform::Native, 2);
    set_timeout_in(20);
  }

  void timeout_expired() final {
    LOG(FATAL) << "CrossPlatformIsolationProbe timed out";
  }

  td::string dir_android_;
  td::string dir_ios_;
  td::string dir_native_;
  Outcome *out_;
  bool close_requested_ = false;
  int destroyed_ = 0;
  td::ActorOwn<td::Td> td_android_;
  td::ActorOwn<td::Td> td_ios_;
  td::ActorOwn<td::Td> td_native_;
};

}  // namespace

TEST(Patch, AndroidFirebaseSmsContractAndEmptyTokenGuard) {
  // Exact frozen contract vector from testdata/contracts/android_tg_integrity/create_request_firebase_sms.json:
  // raw_nonce_hex = 00112233445566778899aabbccddeeff102132435465768798a9bacbdcedfe0f
  // tdlib_nonce   = ABEiM0RVZneImaq7zN3u_xAhMkNUZXaHmKm6y9zt_g8
  // project_id    = 760348033671
  auto raw_nonce = td::hex_decode("00112233445566778899aabbccddeeff102132435465768798a9bacbdcedfe0f").move_as_ok();
  auto type = td::telegram_api::make_object<td::telegram_api::auth_sentCodeTypeFirebaseSms>();
  type->play_integrity_project_id_ = td::int64{760348033671};
  type->play_integrity_nonce_ = td::BufferSlice(raw_nonce);
  type->length_ = 5;

  auto sent = td::telegram_api::make_object<td::telegram_api::auth_sentCode>();
  sent->type_ = std::move(type);
  sent->phone_code_hash_ = "hash-android-tg";
  sent->timeout_ = 60;

  td::SendCodeHelper helper;
  ASSERT_TRUE(helper.on_sent_code(std::move(sent), td::LoginPlatform::Android).is_ok());
  auto info = helper.get_authentication_code_info_object();
  ASSERT_EQ(td::td_api::authenticationCodeTypeFirebaseAndroid::ID, info->type_->get_id());
  auto *fb = static_cast<const td::td_api::authenticationCodeTypeFirebaseAndroid *>(info->type_.get());
  ASSERT_EQ(td::td_api::firebaseDeviceVerificationParametersPlayIntegrity::ID,
            fb->device_verification_parameters_->get_id());
  auto *pi = static_cast<const td::td_api::firebaseDeviceVerificationParametersPlayIntegrity *>(
      fb->device_verification_parameters_.get());
  ASSERT_EQ("ABEiM0RVZneImaq7zN3u_xAhMkNUZXaHmKm6y9zt_g8", pi->nonce_);
  ASSERT_EQ(td::int64{760348033671}, pi->cloud_project_number_);

  // Empty token must be rejected explicitly on mobile platforms.
  auto r_empty = helper.request_firebase_sms("", td::LoginPlatform::Android);
  ASSERT_TRUE(r_empty.is_error());
  ASSERT_EQ(400, r_empty.error().code());

  // Non-empty token populates ONLY play_integrity_token_.
  auto r_ok = helper.request_firebase_sms("SYNTHETIC_CLASSIC_TOKEN", td::LoginPlatform::Android);
  ASSERT_TRUE(r_ok.is_ok());
  ASSERT_EQ("SYNTHETIC_CLASSIC_TOKEN", r_ok.ok().play_integrity_token_);
  ASSERT_EQ("", r_ok.ok().safety_net_token_);
  ASSERT_EQ("", r_ok.ok().ios_push_secret_);
}

TEST(Patch, AndroidApplicationIntegrityRecoveryAndPrefix) {
  auto dir = td::mkdtemp(td::CSlice(), "tdpatch-appint-").move_as_ok();
  td::clear_thread_locals();
  AndroidIntegrityProbe::Outcome out;
  td::ConcurrentScheduler scheduler(0, 0);
  {
    auto guard = scheduler.get_main_guard();
    td::create_actor<AndroidIntegrityProbe>("AndroidIntegrityProbe", dir,
                                            AndroidIntegrityProbe::Mode::RecoverPlayIntegrity, &out)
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
  // Exact frozen contract vector from create_request_app_verification.json:
  ASSERT_EQ("obLD1OX2BxgpOktcbX6PkPHi08S1ppeI", out.updates[0].nonce);
  ASSERT_EQ(td::int64{760348033671}, out.updates[0].cloud_project_number);

  ASSERT_TRUE(out.set_token_ok);
  ASSERT_EQ(400, out.reuse_err_code);
  ASSERT_EQ("Verification not found", out.reuse_err_msg);

  ASSERT_EQ(1u, out.query_results.size());
  const auto &res = out.query_results[0];
  ASSERT_EQ(out.orig_query_id, res.query_id);
  ASSERT_TRUE(res.has_verification_prefix);
  ASSERT_TRUE(res.is_error);
  ASSERT_EQ("DispatchTtlError", res.error_message);

  // Verify exact serialized invokeWithGooglePlayIntegrityPrefix + original auth_sendCode payload!
  td::TlParser parser(res.raw_query);
  ASSERT_EQ(td::telegram_api::invokeWithGooglePlayIntegrityPrefix::ID, parser.fetch_int());
  ASSERT_EQ("obLD1OX2BxgpOktcbX6PkPHi08S1ppeI", parser.fetch_string<td::string>());
  ASSERT_EQ("SYNTHETIC_CLASSIC_INTEGRITY_JWS", parser.fetch_string<td::string>());
  auto remaining = parser.fetch_string_raw<td::string>(out.orig_payload.size());
  ASSERT_EQ(out.orig_payload, remaining);
  parser.fetch_end();
  ASSERT_TRUE(parser.get_error() == nullptr);
}

TEST(Patch, AndroidApplicationIntegrityEmptyTokenUnknownIdAndMalformed) {
  auto dir = td::mkdtemp(td::CSlice(), "tdpatch-appint-err-").move_as_ok();
  td::clear_thread_locals();
  AndroidIntegrityProbe::Outcome out;
  td::ConcurrentScheduler scheduler(0, 0);
  {
    auto guard = scheduler.get_main_guard();
    td::create_actor<AndroidIntegrityProbe>("AndroidIntegrityErrProbe", dir,
                                            AndroidIntegrityProbe::Mode::EmptyTokenAndUnknownIdAndMalformed, &out)
        .release();
  }
  scheduler.start();
  while (scheduler.run_main(1)) {
  }
  scheduler.finish();
  td::clear_thread_locals();
  td::rmrf(dir).ensure();

  ASSERT_TRUE(out.completed);
  // Only the 1 valid challenge should have emitted an update; the 4 malformed challenges must emit zero updates.
  ASSERT_EQ(1u, out.updates.size());
  ASSERT_EQ(400, out.unknown_err_code);
  ASSERT_EQ("Verification not found", out.unknown_err_msg);
  ASSERT_TRUE(out.set_token_ok);
  ASSERT_EQ(5u, out.query_results.size());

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
  ASSERT_EQ(4, invalid_nonce_count);
  ASSERT_EQ(1, verification_failed_count);
}

TEST(Patch, AndroidApplicationIntegrityCloseAbortsSuspendedQuery) {
  auto dir = td::mkdtemp(td::CSlice(), "tdpatch-appint-close-").move_as_ok();
  td::clear_thread_locals();
  AndroidIntegrityProbe::Outcome out;
  td::ConcurrentScheduler scheduler(0, 0);
  {
    auto guard = scheduler.get_main_guard();
    td::create_actor<AndroidIntegrityProbe>("AndroidIntegrityCloseProbe", dir,
                                            AndroidIntegrityProbe::Mode::CloseWhileSuspended, &out)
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

TEST(Patch, SameProcessApplicationVerificationPlatformIsolation) {
  auto dir_android = td::mkdtemp(td::CSlice(), "tdpatch-iso-and-").move_as_ok();
  auto dir_ios = td::mkdtemp(td::CSlice(), "tdpatch-iso-ios-").move_as_ok();
  auto dir_native = td::mkdtemp(td::CSlice(), "tdpatch-iso-nat-").move_as_ok();
  td::clear_thread_locals();
  CrossPlatformIsolationProbe::Outcome out;
  td::ConcurrentScheduler scheduler(0, 0);
  {
    auto guard = scheduler.get_main_guard();
    td::create_actor<CrossPlatformIsolationProbe>("CrossPlatformIsolationProbe", dir_android, dir_ios, dir_native, &out)
        .release();
  }
  scheduler.start();
  while (scheduler.run_main(1)) {
  }
  scheduler.finish();
  td::clear_thread_locals();
  td::rmrf(dir_android).ensure();
  td::rmrf(dir_ios).ensure();
  td::rmrf(dir_native).ensure();

  ASSERT_TRUE(out.completed);

  // Android: only INTEGRITY_CHECK_CLASSIC_ intercepted; APNS_VERIFY_CHECK_ passed through as raw 403.
  ASSERT_EQ(1u, out.android_updates.size());
  ASSERT_EQ("obLD1OX2BxgpOktcbX6PkPHi08S1ppeI", out.android_updates[0].nonce);
  ASSERT_EQ(td::int64{760348033671}, out.android_updates[0].cloud_project_number);
  ASSERT_EQ(2u, out.android_results.size());
  bool android_saw_passthrough = false;
  bool android_saw_recovered = false;
  for (const auto &r : out.android_results) {
    if (r.error_code == 403 && r.error_message == "APNS_VERIFY_CHECK_wrong-platform-for-android" &&
        !r.has_verification_prefix) {
      android_saw_passthrough = true;
    } else if (r.has_verification_prefix && r.error_message == "DispatchTtlError") {
      td::TlParser p(r.raw_query);
      ASSERT_EQ(td::telegram_api::invokeWithGooglePlayIntegrityPrefix::ID, p.fetch_int());
      ASSERT_EQ("obLD1OX2BxgpOktcbX6PkPHi08S1ppeI", p.fetch_string<td::string>());
      ASSERT_EQ("ANDROID_TOKEN_1", p.fetch_string<td::string>());
      ASSERT_EQ(out.android_orig_payload, p.fetch_string_raw<td::string>(out.android_orig_payload.size()));
      p.fetch_end();
      ASSERT_TRUE(p.get_error() == nullptr);
      android_saw_recovered = true;
    }
  }
  ASSERT_TRUE(android_saw_passthrough);
  ASSERT_TRUE(android_saw_recovered);

  // iOS: only APNS_VERIFY_CHECK_ intercepted; INTEGRITY_CHECK_CLASSIC_ passed through as raw 403.
  ASSERT_EQ(1u, out.ios_updates.size());
  ASSERT_EQ("ios-nonce-42", out.ios_updates[0].nonce);
  ASSERT_EQ(td::int64{0}, out.ios_updates[0].cloud_project_number);
  ASSERT_EQ(2u, out.ios_results.size());
  bool ios_saw_passthrough = false;
  bool ios_saw_recovered = false;
  for (const auto &r : out.ios_results) {
    if (r.error_code == 403 &&
        r.error_message ==
            "INTEGRITY_CHECK_CLASSIC_760348033671_a1b2c3d4e5f60718293a4b5c6d7e8f90f1e2d3c4b5a69788" &&
        !r.has_verification_prefix) {
      ios_saw_passthrough = true;
    } else if (r.has_verification_prefix && r.error_message == "DispatchTtlError") {
      td::TlParser p(r.raw_query);
      ASSERT_EQ(td::telegram_api::invokeWithApnsSecretPrefix::ID, p.fetch_int());
      ASSERT_EQ("ios-nonce-42", p.fetch_string<td::string>());
      ASSERT_EQ("IOS_SECRET_1", p.fetch_string<td::string>());
      ASSERT_EQ(out.ios_orig_payload, p.fetch_string_raw<td::string>(out.ios_orig_payload.size()));
      p.fetch_end();
      ASSERT_TRUE(p.get_error() == nullptr);
      ios_saw_recovered = true;
    }
  }
  ASSERT_TRUE(ios_saw_passthrough);
  ASSERT_TRUE(ios_saw_recovered);

  // Native (on Linux/macOS host): verifier disabled, 403 passed through unchanged, setApplicationVerificationToken rejected.
  ASSERT_EQ(0u, out.native_updates.size());
  ASSERT_EQ(1u, out.native_results.size());
  ASSERT_EQ(403, out.native_results[0].error_code);
  ASSERT_TRUE(!out.native_results[0].has_verification_prefix);
  ASSERT_EQ(400, out.native_set_token_err_code);
  ASSERT_EQ("Application verification not allowed", out.native_set_token_err_msg);
}
