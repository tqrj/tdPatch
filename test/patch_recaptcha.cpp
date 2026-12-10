#include "td/actor/ConcurrentScheduler.h"
#include "td/actor/actor.h"
#include "td/telegram/Global.h"
#include "td/telegram/LoginPlatform.h"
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

td::td_api::object_ptr<td::td_api::setTdlibParameters> make_recaptcha_offline_params(
    const td::string &dir, td::int32 api_id, const td::string &api_hash, const td::string &device_model,
    const td::string &system_version, const td::string &app_version, const td::string &sys_lang) {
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

struct RecaptchaCapturedQueryResult {
  td::uint64 query_id = 0;
  bool is_error = false;
  td::int32 error_code = 0;
  td::string error_message;
  bool has_verification_prefix = false;
  td::string raw_query;
};

struct RecaptchaCapturedUpdate {
  td::int64 verification_id = 0;
  td::string action;
  td::string recaptcha_key_id;
};

struct AppVerifyCapturedUpdate {
  td::int64 verification_id = 0;
  td::string nonce;
  td::int64 cloud_project_number = 0;
};

class RecaptchaQueryCollector final : public td::NetQueryCallback {
 public:
  explicit RecaptchaQueryCollector(std::function<void(RecaptchaCapturedQueryResult)> on_done)
      : on_done_(std::move(on_done)) {
  }

  void on_result(td::NetQueryPtr query) final {
    RecaptchaCapturedQueryResult res;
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
  std::function<void(RecaptchaCapturedQueryResult)> on_done_;
};

td::NetQueryPtr make_offline_recaptcha_send_code_query(const td::string &phone, td::int32 api_id,
                                                       const td::string &api_hash, const td::string &err_message,
                                                       td::string *orig_payload_out, td::uint64 *orig_id_out) {
  auto code_settings = td::telegram_api::make_object<td::telegram_api::codeSettings>(
      0, false, false, false, false, true, false, std::vector<td::BufferSlice>{}, "", false);
  auto query = td::G()->net_query_creator().create_unauth(
      td::telegram_api::auth_sendCode(phone, api_id, api_hash, std::move(code_settings)));
  // dispatch_ttl_=0 makes NetQueryDispatcher return the resumed query directly to our callback offline.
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

class RecaptchaProbe final : public td::Actor {
 public:
  enum class Mode {
    RecoverSingle,
    MalformedWhitespaceEmptyAndUnknownId,
    CloseWhileSuspended,
  };

  struct Config {
    td::LoginPlatform platform = td::LoginPlatform::Android;
    td::int32 api_id = 4;
    td::string api_hash = "014b35b6184100b085b0d0572f9b5103";
    td::string device_model = "GooglePixel 9";
    td::string system_version = "SDK 35";
    td::string app_version = "13.4.4 (74071)";
    td::string sys_lang = "en-us";
    td::string err_403;
    td::string submit_token;
  };

  struct Outcome {
    bool completed = false;
    std::vector<RecaptchaCapturedUpdate> recaptcha_updates;
    std::vector<AppVerifyCapturedUpdate> app_verify_updates;
    std::vector<RecaptchaCapturedQueryResult> query_results;
    td::string orig_payload;
    td::uint64 orig_query_id = 0;
    bool set_token_ok = false;
    td::int32 reuse_err_code = 0;
    td::string reuse_err_msg;
    td::int32 unknown_err_code = 0;
    td::string unknown_err_msg;
    td::int32 whitespace_err_code = 0;
    td::string whitespace_err_msg;
  };

  RecaptchaProbe(td::string dir, Config cfg, Mode mode, Outcome *out)
      : dir_(std::move(dir)), cfg_(std::move(cfg)), mode_(mode), out_(out) {
  }

  void on_init_ok() {
    if (mode_ == Mode::RecoverSingle) {
      dispatch_403(cfg_.err_403);
    } else if (mode_ == Mode::MalformedWhitespaceEmptyAndUnknownId) {
      // 1) Unknown verification ID must fail explicitly with 400 Verification not found.
      td::send_closure(td_, &td::Td::request, 20,
                       td::td_api::make_object<td::td_api::setApplicationVerificationToken>(99999, "tok"));
      // 2) Malformed RECAPTCHA_CHECK_ payloads MUST fail with 400 Invalid reCAPTCHA parameters and emit 0 updates.
      dispatch_403("RECAPTCHA_CHECK_login_SYNTHETIC_KEY_WITHOUT_DOUBLE_UNDERSCORE");
      dispatch_403("RECAPTCHA_CHECK_");
      dispatch_403("RECAPTCHA_CHECK___SYNTHETIC_KEY_ONLY");
      dispatch_403("RECAPTCHA_CHECK_login__");
      dispatch_403("RECAPTCHA_CHECK_   __SYNTHETIC_KEY_WHITESPACE_ACTION");
      dispatch_403("RECAPTCHA_CHECK_login__   ");
      dispatch_403(td::string("RECAPTCHA_CHECK_login__\xff\xfe", 25));
      // 3) Valid challenge for testing whitespace-token rejection + empty-token abort + post-abort duplicate rejection.
      dispatch_403(cfg_.err_403);
    } else if (mode_ == Mode::CloseWhileSuspended) {
      dispatch_403(cfg_.err_403);
    }
  }

  void on_recaptcha_update(RecaptchaCapturedUpdate upd) {
    out_->recaptcha_updates.push_back(upd);
    if (mode_ == Mode::RecoverSingle) {
      ASSERT_EQ(0u, out_->query_results.size());
      td::send_closure(
          td_, &td::Td::request, 10,
          td::td_api::make_object<td::td_api::setApplicationVerificationToken>(upd.verification_id, cfg_.submit_token));
      // Reusing the same verification_id must fail explicitly with 400 Verification not found.
      td::send_closure(td_, &td::Td::request, 11,
                       td::td_api::make_object<td::td_api::setApplicationVerificationToken>(
                           upd.verification_id, "SYNTHETIC_DUPLICATE_RECAPTCHA_TOKEN"));
    } else if (mode_ == Mode::MalformedWhitespaceEmptyAndUnknownId) {
      // First submit whitespace-only token -> MUST be rejected with 400 Invalid verification token (leaving query pending!).
      td::send_closure(td_, &td::Td::request, 22,
                       td::td_api::make_object<td::td_api::setApplicationVerificationToken>(upd.verification_id, "   "));
      // Then abort cleanly with empty string "" -> returns Ok and fails original query with 400 VERIFICATION_FAILED.
      td::send_closure(td_, &td::Td::request, 21,
                       td::td_api::make_object<td::td_api::setApplicationVerificationToken>(upd.verification_id, ""));
      // Re-submitting after empty-token abort MUST fail with 400 Verification not found.
      td::send_closure(td_, &td::Td::request, 11,
                       td::td_api::make_object<td::td_api::setApplicationVerificationToken>(
                           upd.verification_id, "SYNTHETIC_AFTER_ABORT_TOKEN"));
    } else if (mode_ == Mode::CloseWhileSuspended) {
      ASSERT_EQ(0u, out_->query_results.size());
      request_close();
    }
  }

  void on_app_verify_update(AppVerifyCapturedUpdate upd) {
    out_->app_verify_updates.push_back(std::move(upd));
  }

  void on_query_result(RecaptchaCapturedQueryResult res) {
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
    } else if (req_id == 22) {
      out_->whitespace_err_code = code;
      out_->whitespace_err_msg = std::move(message);
    } else {
      LOG(FATAL) << "Unexpected RecaptchaProbe error id=" << req_id << " code=" << code << " msg=" << message;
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
    explicit Callback(td::ActorId<RecaptchaProbe> owner) : owner_(owner) {
    }
    ~Callback() final {
      td::send_closure_later(owner_, &RecaptchaProbe::on_destroyed);
    }
    void on_result(td::uint64 id, td::td_api::object_ptr<td::td_api::Object> result) final {
      if (id == 2) {
        td::send_closure_later(owner_, &RecaptchaProbe::on_init_ok);
      } else if (id == 10 || id == 21) {
        ASSERT_EQ(td::td_api::ok::ID, result->get_id());
        td::send_closure_later(owner_, &RecaptchaProbe::on_set_token_ok, id);
      } else if (id == 0 && result != nullptr) {
        if (result->get_id() == td::td_api::updateApplicationRecaptchaVerificationRequired::ID) {
          auto *u = static_cast<const td::td_api::updateApplicationRecaptchaVerificationRequired *>(result.get());
          RecaptchaCapturedUpdate upd{u->verification_id_, u->action_, u->recaptcha_key_id_};
          td::send_closure_later(owner_, &RecaptchaProbe::on_recaptcha_update, std::move(upd));
        } else if (result->get_id() == td::td_api::updateApplicationVerificationRequired::ID) {
          auto *u = static_cast<const td::td_api::updateApplicationVerificationRequired *>(result.get());
          AppVerifyCapturedUpdate upd{u->verification_id_, u->nonce_, u->cloud_project_number_};
          td::send_closure_later(owner_, &RecaptchaProbe::on_app_verify_update, std::move(upd));
        } else if (result->get_id() == td::td_api::updateAuthorizationState::ID &&
                   static_cast<const td::td_api::updateAuthorizationState *>(result.get())
                           ->authorization_state_->get_id() == td::td_api::authorizationStateClosed::ID) {
          td::send_closure_later(owner_, &RecaptchaProbe::on_closed);
        }
      }
    }
    void on_error(td::uint64 id, td::td_api::object_ptr<td::td_api::error> error) final {
      td::send_closure_later(owner_, &RecaptchaProbe::on_req_error, id, error->code_, error->message_);
    }

   private:
    td::ActorId<RecaptchaProbe> owner_;
  };

  void dispatch_403(td::string err_msg) {
    auto owner = actor_id(this);
    auto *orig_payload = &out_->orig_payload;
    auto *orig_id = &out_->orig_query_id;
    auto api_id = cfg_.api_id;
    auto api_hash = cfg_.api_hash;
    auto collector = td::create_actor<RecaptchaQueryCollector>(
        "RecaptchaQueryCollector",
        [owner](RecaptchaCapturedQueryResult res) {
          td::send_closure_later(owner, &RecaptchaProbe::on_query_result, std::move(res));
        });
    auto cb = td::ActorShared<td::NetQueryCallback>(std::move(collector));
    td::send_lambda(td_, [err_msg = std::move(err_msg), cb = std::move(cb), orig_payload, orig_id, api_id,
                          api_hash = std::move(api_hash)]() mutable {
      auto query = make_offline_recaptcha_send_code_query("+15550109901", api_id, api_hash, err_msg, orig_payload, orig_id);
      td::G()->net_query_dispatcher().dispatch_with_callback(std::move(query), std::move(cb));
    });
  }

  void maybe_finish() {
    if (close_requested_) {
      return;
    }
    if (mode_ == Mode::RecoverSingle) {
      if (out_->set_token_ok && out_->reuse_err_code != 0 && out_->query_results.size() == 1) {
        request_close();
      }
    } else if (mode_ == Mode::MalformedWhitespaceEmptyAndUnknownId) {
      if (out_->set_token_ok && out_->unknown_err_code != 0 && out_->whitespace_err_code != 0 &&
          out_->reuse_err_code != 0 && out_->query_results.size() == 8) {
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
    opts.login_platform = cfg_.platform;
    td_ = td::create_actor<td::Td>("RecaptchaTd", td::make_unique<Callback>(actor_id(this)), std::move(opts));
    td::send_closure(td_, &td::Td::request, 1,
                     td::td_api::make_object<td::td_api::setNetworkType>(
                         td::td_api::make_object<td::td_api::networkTypeNone>()));
    td::send_closure(td_, &td::Td::request, 2,
                     make_recaptcha_offline_params(dir_, cfg_.api_id, cfg_.api_hash, cfg_.device_model,
                                                   cfg_.system_version, cfg_.app_version, cfg_.sys_lang));
    set_timeout_in(20);
  }

  void timeout_expired() final {
    LOG(FATAL) << "RecaptchaProbe timed out";
  }

  td::string dir_;
  Config cfg_;
  Mode mode_;
  Outcome *out_;
  bool close_requested_ = false;
  td::ActorOwn<td::Td> td_;
};

class RecaptchaCrossKindIsolationProbe final : public td::Actor {
 public:
  struct Outcome {
    bool completed = false;
    std::vector<AppVerifyCapturedUpdate> android_app_updates;
    std::vector<RecaptchaCapturedUpdate> android_recaptcha_updates;
    std::vector<RecaptchaCapturedQueryResult> android_results;
    td::uint64 android_integrity_qid = 0;
    td::uint64 android_recaptcha_qid = 0;
    td::string android_integrity_payload;
    td::string android_recaptcha_payload;
    bool android_integrity_still_suspended_after_recaptcha = false;

    std::vector<AppVerifyCapturedUpdate> ios_app_updates;
    std::vector<RecaptchaCapturedUpdate> ios_recaptcha_updates;
    std::vector<RecaptchaCapturedQueryResult> ios_results;
    td::uint64 ios_apns_qid = 0;
    td::uint64 ios_recaptcha_qid = 0;
    td::string ios_apns_payload;
    td::string ios_recaptcha_payload;
    bool ios_apns_still_suspended_after_recaptcha = false;

    std::vector<RecaptchaCapturedUpdate> native_recaptcha_updates;
    std::vector<RecaptchaCapturedQueryResult> native_results;
    td::int32 native_set_token_err_code = 0;
    td::string native_set_token_err_msg;
  };

  RecaptchaCrossKindIsolationProbe(td::string dir_android, td::string dir_ios, td::string dir_native, Outcome *out)
      : dir_android_(std::move(dir_android))
      , dir_ios_(std::move(dir_ios))
      , dir_native_(std::move(dir_native))
      , out_(out) {
  }

  void on_init_ok(int idx) {
    if (idx == 0) {
      // Android: suspend BOTH an Integrity query AND a reCAPTCHA query concurrently in the same client!
      dispatch_403(td_android_, 0, "+15550109911", 4, "014b35b6184100b085b0d0572f9b5103",
                   "INTEGRITY_CHECK_CLASSIC_760348033671_a1b2c3d4e5f60718293a4b5c6d7e8f90f1e2d3c4b5a69788",
                   &out_->android_integrity_payload, &out_->android_integrity_qid);
      dispatch_403(td_android_, 0, "+15550109912", 4, "014b35b6184100b085b0d0572f9b5103",
                   "RECAPTCHA_CHECK_login__SYNTHETIC_ANDROID_KEY_ID_ISO", &out_->android_recaptcha_payload,
                   &out_->android_recaptcha_qid);
    } else if (idx == 1) {
      // iOS: suspend BOTH an APNS query AND a reCAPTCHA query concurrently in the same client!
      dispatch_403(td_ios_, 1, "+15550109921", 8, "7245de8e747a0d6fbe11f7cc14fcc0bb",
                   "APNS_VERIFY_CHECK_SYNTH_IOS_ISO_NONCE", &out_->ios_apns_payload, &out_->ios_apns_qid);
      dispatch_403(td_ios_, 1, "+15550109922", 8, "7245de8e747a0d6fbe11f7cc14fcc0bb",
                   "RECAPTCHA_CHECK_auth_login__SYNTHETIC_IOS_KEY_ID_ISO", &out_->ios_recaptcha_payload,
                   &out_->ios_recaptcha_qid);
    } else {
      // Native (Linux/macOS): RECAPTCHA_CHECK_ MUST NOT be intercepted; passes through as raw 403.
      dispatch_403(td_native_, 2, "+15550109931", 4, "014b35b6184100b085b0d0572f9b5103",
                   "RECAPTCHA_CHECK_login__SYNTHETIC_NATIVE_KEY_ID", nullptr, nullptr);
      td::send_closure(td_native_, &td::Td::request, 30,
                       td::td_api::make_object<td::td_api::setApplicationVerificationToken>(1, "tok"));
    }
  }

  void on_app_verify_update(int idx, AppVerifyCapturedUpdate upd) {
    if (idx == 0) {
      out_->android_app_updates.push_back(std::move(upd));
      maybe_answer_android();
    } else if (idx == 1) {
      out_->ios_app_updates.push_back(std::move(upd));
      maybe_answer_ios();
    }
  }

  void on_recaptcha_update(int idx, RecaptchaCapturedUpdate upd) {
    if (idx == 0) {
      out_->android_recaptcha_updates.push_back(std::move(upd));
      maybe_answer_android();
    } else if (idx == 1) {
      out_->ios_recaptcha_updates.push_back(std::move(upd));
      maybe_answer_ios();
    } else {
      out_->native_recaptcha_updates.push_back(std::move(upd));
    }
  }

  void on_query_result(int idx, RecaptchaCapturedQueryResult res) {
    if (idx == 0) {
      out_->android_results.push_back(std::move(res));
      if (out_->android_results.size() == 1 && !android_answered_integrity_) {
        // Only reCAPTCHA should have completed so far; Integrity must still be suspended!
        out_->android_integrity_still_suspended_after_recaptcha =
            (out_->android_results[0].query_id == out_->android_recaptcha_qid);
        android_answered_integrity_ = true;
        td::send_closure(td_android_, &td::Td::request, 12,
                         td::td_api::make_object<td::td_api::setApplicationVerificationToken>(
                             out_->android_app_updates[0].verification_id, "SYNTHETIC_ANDROID_INT_TOKEN"));
      }
    } else if (idx == 1) {
      out_->ios_results.push_back(std::move(res));
      if (out_->ios_results.size() == 1 && !ios_answered_apns_) {
        // Only reCAPTCHA should have completed so far; APNS must still be suspended!
        out_->ios_apns_still_suspended_after_recaptcha = (out_->ios_results[0].query_id == out_->ios_recaptcha_qid);
        ios_answered_apns_ = true;
        td::send_closure(td_ios_, &td::Td::request, 22,
                         td::td_api::make_object<td::td_api::setApplicationVerificationToken>(
                             out_->ios_app_updates[0].verification_id, "SYNTHETIC_IOS_APNS_SECRET"));
      }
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
    LOG(FATAL) << "Unexpected RecaptchaCrossKindIsolationProbe error idx=" << idx << " id=" << req_id << " code=" << code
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
    Callback(td::ActorId<RecaptchaCrossKindIsolationProbe> owner, int idx) : owner_(owner), idx_(idx) {
    }
    ~Callback() final {
      td::send_closure_later(owner_, &RecaptchaCrossKindIsolationProbe::on_destroyed);
    }
    void on_result(td::uint64 id, td::td_api::object_ptr<td::td_api::Object> result) final {
      if (id == 2) {
        td::send_closure_later(owner_, &RecaptchaCrossKindIsolationProbe::on_init_ok, idx_);
      } else if (id == 0 && result != nullptr) {
        if (result->get_id() == td::td_api::updateApplicationVerificationRequired::ID) {
          auto *u = static_cast<const td::td_api::updateApplicationVerificationRequired *>(result.get());
          td::send_closure_later(owner_, &RecaptchaCrossKindIsolationProbe::on_app_verify_update, idx_,
                                 AppVerifyCapturedUpdate{u->verification_id_, u->nonce_, u->cloud_project_number_});
        } else if (result->get_id() == td::td_api::updateApplicationRecaptchaVerificationRequired::ID) {
          auto *u = static_cast<const td::td_api::updateApplicationRecaptchaVerificationRequired *>(result.get());
          td::send_closure_later(owner_, &RecaptchaCrossKindIsolationProbe::on_recaptcha_update, idx_,
                                 RecaptchaCapturedUpdate{u->verification_id_, u->action_, u->recaptcha_key_id_});
        } else if (result->get_id() == td::td_api::updateAuthorizationState::ID &&
                   static_cast<const td::td_api::updateAuthorizationState *>(result.get())
                           ->authorization_state_->get_id() == td::td_api::authorizationStateClosed::ID) {
          td::send_closure_later(owner_, &RecaptchaCrossKindIsolationProbe::on_closed, idx_);
        }
      }
    }
    void on_error(td::uint64 id, td::td_api::object_ptr<td::td_api::error> error) final {
      td::send_closure_later(owner_, &RecaptchaCrossKindIsolationProbe::on_req_error, idx_, id, error->code_,
                             error->message_);
    }

   private:
    td::ActorId<RecaptchaCrossKindIsolationProbe> owner_;
    int idx_;
  };

  void maybe_answer_android() {
    if (!android_answered_recaptcha_ && out_->android_app_updates.size() == 1 &&
        out_->android_recaptcha_updates.size() == 1) {
      android_answered_recaptcha_ = true;
      // Answer reCAPTCHA FIRST out-of-order to verify strict ID/type isolation from suspended Integrity!
      td::send_closure(td_android_, &td::Td::request, 11,
                       td::td_api::make_object<td::td_api::setApplicationVerificationToken>(
                           out_->android_recaptcha_updates[0].verification_id, "SYNTHETIC_ANDROID_RECAP_TOKEN"));
    }
  }

  void maybe_answer_ios() {
    if (!ios_answered_recaptcha_ && out_->ios_app_updates.size() == 1 && out_->ios_recaptcha_updates.size() == 1) {
      ios_answered_recaptcha_ = true;
      // Answer reCAPTCHA FIRST out-of-order to verify strict ID/type isolation from suspended APNS!
      td::send_closure(td_ios_, &td::Td::request, 21,
                       td::td_api::make_object<td::td_api::setApplicationVerificationToken>(
                           out_->ios_recaptcha_updates[0].verification_id, "SYNTHETIC_IOS_RECAP_TOKEN"));
    }
  }

  void dispatch_403(td::ActorOwn<td::Td> &td_actor, int idx, td::string phone, td::int32 api_id, td::string api_hash,
                    td::string err_msg, td::string *orig_payload, td::uint64 *orig_qid) {
    auto owner = actor_id(this);
    auto collector = td::create_actor<RecaptchaQueryCollector>(
        "RecapIsoCollector", [owner, idx](RecaptchaCapturedQueryResult res) {
          td::send_closure_later(owner, &RecaptchaCrossKindIsolationProbe::on_query_result, idx, std::move(res));
        });
    auto cb = td::ActorShared<td::NetQueryCallback>(std::move(collector));
    td::send_lambda(td_actor, [phone = std::move(phone), api_id, api_hash = std::move(api_hash),
                               err_msg = std::move(err_msg), cb = std::move(cb), orig_payload, orig_qid]() mutable {
      auto query = make_offline_recaptcha_send_code_query(phone, api_id, api_hash, err_msg, orig_payload, orig_qid);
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

  void start_client(td::ActorOwn<td::Td> &td_actor, const td::string &dir, td::LoginPlatform platform, td::int32 api_id,
                    const td::string &api_hash, int idx) {
    td::Td::Options opts;
    opts.login_platform = platform;
    td_actor = td::create_actor<td::Td>("RecapIsoTd", td::make_unique<Callback>(actor_id(this), idx), std::move(opts));
    td::send_closure(td_actor, &td::Td::request, 1,
                     td::td_api::make_object<td::td_api::setNetworkType>(
                         td::td_api::make_object<td::td_api::networkTypeNone>()));
    td::send_closure(td_actor, &td::Td::request, 2,
                     make_recaptcha_offline_params(dir, api_id, api_hash, "Device", "OS", "13.5 (30500)", "en"));
  }

  void start_up() final {
    start_client(td_android_, dir_android_, td::LoginPlatform::Android, 4, "014b35b6184100b085b0d0572f9b5103", 0);
    start_client(td_ios_, dir_ios_, td::LoginPlatform::Ios, 8, "7245de8e747a0d6fbe11f7cc14fcc0bb", 1);
    start_client(td_native_, dir_native_, td::LoginPlatform::Native, 4, "014b35b6184100b085b0d0572f9b5103", 2);
    set_timeout_in(20);
  }

  void timeout_expired() final {
    LOG(FATAL) << "RecaptchaCrossKindIsolationProbe timed out";
  }

  td::string dir_android_;
  td::string dir_ios_;
  td::string dir_native_;
  Outcome *out_;
  bool android_answered_recaptcha_ = false;
  bool android_answered_integrity_ = false;
  bool ios_answered_recaptcha_ = false;
  bool ios_answered_apns_ = false;
  bool close_requested_ = false;
  int destroyed_ = 0;
  td::ActorOwn<td::Td> td_android_;
  td::ActorOwn<td::Td> td_ios_;
  td::ActorOwn<td::Td> td_native_;
};

void run_recaptcha_probe(const td::string &prefix, RecaptchaProbe::Config cfg, RecaptchaProbe::Mode mode,
                         RecaptchaProbe::Outcome *out) {
  auto dir = td::mkdtemp(td::CSlice(), prefix).move_as_ok();
  td::clear_thread_locals();
  td::ConcurrentScheduler scheduler(0, 0);
  {
    auto guard = scheduler.get_main_guard();
    td::create_actor<RecaptchaProbe>("RecaptchaProbe", dir, std::move(cfg), mode, out).release();
  }
  scheduler.start();
  while (scheduler.run_main(1)) {
  }
  scheduler.finish();
  td::clear_thread_locals();
  td::rmrf(dir).ensure();
}

}  // namespace

TEST(Patch, RecaptchaAndroidAndIosRecoveryAndPrefix) {
  // 1) Frozen Android contract vector from testdata/contracts/mobile_recaptcha/challenge_mapping_android_ios.json
  {
    RecaptchaProbe::Config cfg;
    cfg.platform = td::LoginPlatform::Android;
    cfg.api_id = 4;
    cfg.api_hash = "014b35b6184100b085b0d0572f9b5103";
    cfg.device_model = "GooglePixel 9";
    cfg.system_version = "SDK 35";
    cfg.app_version = "13.4.4 (74071)";
    cfg.sys_lang = "en-us";
    cfg.err_403 = "RECAPTCHA_CHECK_login__SYNTHETIC_ANDROID_KEY_ID_001";
    cfg.submit_token = "SYNTHETIC_RECAPTCHA_TOKEN_ANDROID_001";

    RecaptchaProbe::Outcome out;
    run_recaptcha_probe("tdpatch-recap-and-", std::move(cfg), RecaptchaProbe::Mode::RecoverSingle, &out);

    ASSERT_TRUE(out.completed);
    ASSERT_EQ(0u, out.app_verify_updates.size());
    ASSERT_EQ(1u, out.recaptcha_updates.size());
    ASSERT_TRUE(out.recaptcha_updates[0].verification_id > 0);
    ASSERT_EQ("login", out.recaptcha_updates[0].action);
    ASSERT_EQ("SYNTHETIC_ANDROID_KEY_ID_001", out.recaptcha_updates[0].recaptcha_key_id);
    ASSERT_TRUE(out.set_token_ok);
    ASSERT_EQ(400, out.reuse_err_code);
    ASSERT_EQ("Verification not found", out.reuse_err_msg);
    ASSERT_EQ(1u, out.query_results.size());

    const auto &res = out.query_results[0];
    ASSERT_EQ(out.orig_query_id, res.query_id);
    ASSERT_TRUE(res.has_verification_prefix);
    ASSERT_TRUE(res.is_error);
    ASSERT_EQ("DispatchTtlError", res.error_message);

    // Exact serialized invokeWithReCaptchaPrefix#adbb0f94(token) + original auth_sendCode payload!
    td::TlParser parser(res.raw_query);
    ASSERT_EQ(td::telegram_api::invokeWithReCaptchaPrefix::ID, parser.fetch_int());
    ASSERT_EQ("SYNTHETIC_RECAPTCHA_TOKEN_ANDROID_001", parser.fetch_string<td::string>());
    ASSERT_EQ(out.orig_payload, parser.fetch_string_raw<td::string>(out.orig_payload.size()));
    parser.fetch_end();
    ASSERT_TRUE(parser.get_error() == nullptr);
  }

  // 2) Frozen iOS contract vector (single underscore preserved in action: auth_login)
  {
    RecaptchaProbe::Config cfg;
    cfg.platform = td::LoginPlatform::Ios;
    cfg.api_id = 8;
    cfg.api_hash = "7245de8e747a0d6fbe11f7cc14fcc0bb";
    cfg.device_model = "iPhone 15 Pro";
    cfg.system_version = "18.3.1";
    cfg.app_version = "13.5 (30500)";
    cfg.sys_lang = "en-US";
    cfg.err_403 = "RECAPTCHA_CHECK_auth_login__SYNTHETIC_IOS_KEY_ID_002";
    cfg.submit_token = "SYNTHETIC_RECAPTCHA_TOKEN_IOS_002";

    RecaptchaProbe::Outcome out;
    run_recaptcha_probe("tdpatch-recap-ios-", std::move(cfg), RecaptchaProbe::Mode::RecoverSingle, &out);

    ASSERT_TRUE(out.completed);
    ASSERT_EQ(0u, out.app_verify_updates.size());
    ASSERT_EQ(1u, out.recaptcha_updates.size());
    ASSERT_TRUE(out.recaptcha_updates[0].verification_id > 0);
    ASSERT_EQ("auth_login", out.recaptcha_updates[0].action);
    ASSERT_EQ("SYNTHETIC_IOS_KEY_ID_002", out.recaptcha_updates[0].recaptcha_key_id);
    ASSERT_TRUE(out.set_token_ok);
    ASSERT_EQ(400, out.reuse_err_code);
    ASSERT_EQ("Verification not found", out.reuse_err_msg);
    ASSERT_EQ(1u, out.query_results.size());

    const auto &res = out.query_results[0];
    ASSERT_EQ(out.orig_query_id, res.query_id);
    ASSERT_TRUE(res.has_verification_prefix);
    ASSERT_TRUE(res.is_error);
    ASSERT_EQ("DispatchTtlError", res.error_message);

    td::TlParser parser(res.raw_query);
    ASSERT_EQ(td::telegram_api::invokeWithReCaptchaPrefix::ID, parser.fetch_int());
    ASSERT_EQ("SYNTHETIC_RECAPTCHA_TOKEN_IOS_002", parser.fetch_string<td::string>());
    ASSERT_EQ(out.orig_payload, parser.fetch_string_raw<td::string>(out.orig_payload.size()));
    parser.fetch_end();
    ASSERT_TRUE(parser.get_error() == nullptr);
  }
}

TEST(Patch, RecaptchaMalformedEmptyTokenWhitespaceAndUnknownId) {
  for (td::LoginPlatform plat : {td::LoginPlatform::Android, td::LoginPlatform::Ios}) {
    RecaptchaProbe::Config cfg;
    cfg.platform = plat;
    cfg.api_id = plat == td::LoginPlatform::Ios ? 8 : 4;
    cfg.api_hash = plat == td::LoginPlatform::Ios ? "7245de8e747a0d6fbe11f7cc14fcc0bb"
                                                  : "014b35b6184100b085b0d0572f9b5103";
    cfg.err_403 = "RECAPTCHA_CHECK_login__SYNTHETIC_ABORT_KEY";

    RecaptchaProbe::Outcome out;
    run_recaptcha_probe("tdpatch-recap-err-", std::move(cfg),
                        RecaptchaProbe::Mode::MalformedWhitespaceEmptyAndUnknownId, &out);

    ASSERT_TRUE(out.completed);
    // Only the 1 valid challenge should emit an update; all 7 malformed challenges must emit zero updates.
    ASSERT_EQ(1u, out.recaptcha_updates.size());
    ASSERT_EQ(0u, out.app_verify_updates.size());
    ASSERT_EQ(400, out.unknown_err_code);
    ASSERT_EQ("Verification not found", out.unknown_err_msg);
    ASSERT_EQ(400, out.whitespace_err_code);
    ASSERT_EQ("Invalid verification token", out.whitespace_err_msg);
    ASSERT_TRUE(out.set_token_ok);
    ASSERT_EQ(400, out.reuse_err_code);
    ASSERT_EQ("Verification not found", out.reuse_err_msg);
    ASSERT_EQ(8u, out.query_results.size());

    int invalid_params_count = 0;
    int verification_failed_count = 0;
    for (const auto &res : out.query_results) {
      ASSERT_TRUE(res.is_error);
      ASSERT_TRUE(!res.has_verification_prefix);
      ASSERT_EQ(400, res.error_code);
      if (res.error_message == "Invalid reCAPTCHA parameters") {
        invalid_params_count++;
      } else if (res.error_message == "VERIFICATION_FAILED") {
        verification_failed_count++;
      } else {
        LOG(FATAL) << "Unexpected error message: " << res.error_message;
      }
    }
    ASSERT_EQ(7, invalid_params_count);
    ASSERT_EQ(1, verification_failed_count);
  }
}

TEST(Patch, RecaptchaCloseAbortsSuspendedQueries) {
  for (td::LoginPlatform plat : {td::LoginPlatform::Android, td::LoginPlatform::Ios}) {
    RecaptchaProbe::Config cfg;
    cfg.platform = plat;
    cfg.api_id = plat == td::LoginPlatform::Ios ? 8 : 4;
    cfg.api_hash = plat == td::LoginPlatform::Ios ? "7245de8e747a0d6fbe11f7cc14fcc0bb"
                                                  : "014b35b6184100b085b0d0572f9b5103";
    cfg.err_403 = "RECAPTCHA_CHECK_login__SYNTHETIC_CLOSE_KEY";

    RecaptchaProbe::Outcome out;
    run_recaptcha_probe("tdpatch-recap-close-", std::move(cfg), RecaptchaProbe::Mode::CloseWhileSuspended, &out);

    ASSERT_TRUE(out.completed);
    ASSERT_EQ(1u, out.recaptcha_updates.size());
    ASSERT_EQ(1u, out.query_results.size());
    ASSERT_TRUE(out.query_results[0].is_error);
    ASSERT_EQ(500, out.query_results[0].error_code);
    ASSERT_EQ("Request aborted", out.query_results[0].error_message);
    ASSERT_TRUE(!out.query_results[0].has_verification_prefix);
  }
}

TEST(Patch, RecaptchaStrictIsolationFromIntegrityApnsAndNative) {
  auto dir_android = td::mkdtemp(td::CSlice(), "tdpatch-recap-iso-and-").move_as_ok();
  auto dir_ios = td::mkdtemp(td::CSlice(), "tdpatch-recap-iso-ios-").move_as_ok();
  auto dir_native = td::mkdtemp(td::CSlice(), "tdpatch-recap-iso-nat-").move_as_ok();
  td::clear_thread_locals();
  RecaptchaCrossKindIsolationProbe::Outcome out;
  td::ConcurrentScheduler scheduler(0, 0);
  {
    auto guard = scheduler.get_main_guard();
    td::create_actor<RecaptchaCrossKindIsolationProbe>("RecapIsoProbe", dir_android, dir_ios, dir_native, &out)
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

  // Android: Integrity & reCAPTCHA coexist in the same client with strictly distinct VerificationIds & prefixes!
  ASSERT_EQ(1u, out.android_app_updates.size());
  ASSERT_EQ(1u, out.android_recaptcha_updates.size());
  ASSERT_TRUE(out.android_app_updates[0].verification_id != out.android_recaptcha_updates[0].verification_id);
  ASSERT_TRUE(out.android_integrity_still_suspended_after_recaptcha);
  ASSERT_EQ(2u, out.android_results.size());
  bool saw_and_recap = false;
  bool saw_and_int = false;
  for (const auto &r : out.android_results) {
    ASSERT_TRUE(r.has_verification_prefix);
    ASSERT_EQ("DispatchTtlError", r.error_message);
    td::TlParser p(r.raw_query);
    if (r.query_id == out.android_recaptcha_qid) {
      ASSERT_EQ(td::telegram_api::invokeWithReCaptchaPrefix::ID, p.fetch_int());
      ASSERT_EQ("SYNTHETIC_ANDROID_RECAP_TOKEN", p.fetch_string<td::string>());
      ASSERT_EQ(out.android_recaptcha_payload, p.fetch_string_raw<td::string>(out.android_recaptcha_payload.size()));
      saw_and_recap = true;
    } else if (r.query_id == out.android_integrity_qid) {
      ASSERT_EQ(td::telegram_api::invokeWithGooglePlayIntegrityPrefix::ID, p.fetch_int());
      ASSERT_EQ("obLD1OX2BxgpOktcbX6PkPHi08S1ppeI", p.fetch_string<td::string>());
      ASSERT_EQ("SYNTHETIC_ANDROID_INT_TOKEN", p.fetch_string<td::string>());
      ASSERT_EQ(out.android_integrity_payload, p.fetch_string_raw<td::string>(out.android_integrity_payload.size()));
      saw_and_int = true;
    }
    p.fetch_end();
    ASSERT_TRUE(p.get_error() == nullptr);
  }
  ASSERT_TRUE(saw_and_recap);
  ASSERT_TRUE(saw_and_int);

  // iOS: APNS & reCAPTCHA coexist in the same client with strictly distinct VerificationIds & prefixes!
  ASSERT_EQ(1u, out.ios_app_updates.size());
  ASSERT_EQ(1u, out.ios_recaptcha_updates.size());
  ASSERT_TRUE(out.ios_app_updates[0].verification_id != out.ios_recaptcha_updates[0].verification_id);
  ASSERT_TRUE(out.ios_apns_still_suspended_after_recaptcha);
  ASSERT_EQ(2u, out.ios_results.size());
  bool saw_ios_recap = false;
  bool saw_ios_apns = false;
  for (const auto &r : out.ios_results) {
    ASSERT_TRUE(r.has_verification_prefix);
    ASSERT_EQ("DispatchTtlError", r.error_message);
    td::TlParser p(r.raw_query);
    if (r.query_id == out.ios_recaptcha_qid) {
      ASSERT_EQ(td::telegram_api::invokeWithReCaptchaPrefix::ID, p.fetch_int());
      ASSERT_EQ("SYNTHETIC_IOS_RECAP_TOKEN", p.fetch_string<td::string>());
      ASSERT_EQ(out.ios_recaptcha_payload, p.fetch_string_raw<td::string>(out.ios_recaptcha_payload.size()));
      saw_ios_recap = true;
    } else if (r.query_id == out.ios_apns_qid) {
      ASSERT_EQ(td::telegram_api::invokeWithApnsSecretPrefix::ID, p.fetch_int());
      ASSERT_EQ("SYNTH_IOS_ISO_NONCE", p.fetch_string<td::string>());
      ASSERT_EQ("SYNTHETIC_IOS_APNS_SECRET", p.fetch_string<td::string>());
      ASSERT_EQ(out.ios_apns_payload, p.fetch_string_raw<td::string>(out.ios_apns_payload.size()));
      saw_ios_apns = true;
    }
    p.fetch_end();
    ASSERT_TRUE(p.get_error() == nullptr);
  }
  ASSERT_TRUE(saw_ios_recap);
  ASSERT_TRUE(saw_ios_apns);

  // Native (Linux/macOS host): RECAPTCHA_CHECK_ is NOT intercepted and setApplicationVerificationToken is rejected.
  ASSERT_EQ(0u, out.native_recaptcha_updates.size());
  ASSERT_EQ(1u, out.native_results.size());
  ASSERT_EQ(403, out.native_results[0].error_code);
  ASSERT_EQ("RECAPTCHA_CHECK_login__SYNTHETIC_NATIVE_KEY_ID", out.native_results[0].error_message);
  ASSERT_TRUE(!out.native_results[0].has_verification_prefix);
  ASSERT_EQ(400, out.native_set_token_err_code);
  ASSERT_EQ("Application verification not allowed", out.native_set_token_err_msg);
}
