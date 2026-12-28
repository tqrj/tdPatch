#!/usr/bin/env python3
"""核对升级前后的自有补丁增删行；这是源码审计，不替代行为回归。"""

from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
OLD_UPSTREAM = "d1085f9cebc5a62379991ae1652673954f229c1f"
OLD_PATCHED = "401e262ed08c4d9a4db27082e80de4df4aee96c5"
UPSTREAM = "b04fce43724cbbe58646f8a1966bb8fc9c3c2a6d"
P5 = "3dc1d05db34db1db385643f0dc97610f20ba2f53"

# 以 c6174a257e2032d142c62eab429847989078ecca 为底，在独立索引重放 p5 和七份
# 已审查补丁得到的 Git 对象。固定完整子树和 p5 导出表，发布时无需另取上游历史。
SCOPE = ("td", "tdclientjson_export_list")
# #159 在 v1.8.71-p6 (46da304d，td 子树 f22b43f56a058115203dcc392e533af64450f2c1)
# 的独立索引仅重放 td/generate/compat、生成器与构建规则、KeyboardButton.cpp。
# 此候选只允许重放后的完整子树。td_api、telegram_api 协议表和 C 导出表不变。
REVIEWED_237 = [
    "040000 tree 835d6a1ea73fbd435f22b7a95f0bbaa14fff6cf2\ttd",
    "100644 blob 46bf2a1fa394058650d531e70e7f44c619bd2049\ttdclientjson_export_list",
]


def git(*args):
    return subprocess.check_output(
        ["git", "-C", str(ROOT), *args], text=True, encoding="utf-8"
    )


def delta(*revisions):
    changes = {}
    path = None
    for line in git(
        "diff", "--no-ext-diff", "--no-renames", "--unified=0", *revisions, "--", "td"
    ).splitlines():
        if line.startswith("+++ "):
            path = line[6:] if line.startswith("+++ b/") else path
        elif line.startswith("--- a/"):
            path = line[6:]
        elif line.startswith("--- "):
            continue
        elif line.startswith(("+", "-")):
            changes.setdefault(path, []).append(line)
    return changes


def check_layer237():
    # 分别检查提交、暂存区和工作区，避免反向修改互相抵消。由 Git 按仓库属性处理 CRLF。
    entries = git("ls-tree", "HEAD", "--", *SCOPE).splitlines()
    if entries != REVIEWED_237:
        raise SystemExit("layer 237 源码树或 C 导出表与审阅结果不符，实际对象为\n" + "\n".join(entries))
    for label, args in (("暂存区", ("--cached", "HEAD")), ("工作区", ())):
        changes = git("diff", "--no-ext-diff", "--no-renames", "--name-status", *args, "--", *SCOPE)
        if changes:
            raise SystemExit(f"layer 237 {label}存在未审阅的差异\n{changes}")
    others = git("ls-files", "--others", "--exclude-standard", "--", *SCOPE)
    if others:
        raise SystemExit(f"layer 237 存在未跟踪文件\n{others}")


def main():
    # Windows runner 的重定向输出默认可能是 cp1252，中文审计结果必须使用 UTF-8。
    sys.stdout.reconfigure(encoding="utf-8")
    sys.stderr.reconfigure(encoding="utf-8")
    expected = delta(OLD_UPSTREAM, OLD_PATCHED)
    old_messages = expected.pop("td/telegram/MessagesManager.cpp")
    # Archive 重算已由上游 6a7cd24b6 整段删除，不能复活旧代码来保留空指针保护。
    # 错误分类函数搬到了 MessageQueryManager；保留原来的 wait 范围识别。
    moved = [
        '-      if (!begins_with(error_message, "Too Many Requests: retry after ")) {',
        '+      if (!begins_with(error_message, "Too Many Requests: retry after ") &&',
        '+          Global::get_retry_after(error_code, error_message) == 0) {',
    ]
    if old_messages[-3:] != moved:
        raise SystemExit("旧限流补丁基线不匹配")
    expected["td/telegram/MessageQueryManager.cpp"] = moved

    # AuthManager 在保留旧导入重放与关闭保护的基础上，透传每 client 不可变 LoginPlatform 给 SendCodeHelper。
    old_auth = expected["td/telegram/AuthManager.cpp"]
    split_idx = old_auth.index("+  init_managers_after_authorization();")
    auth_platform_delta = r"""+  auto r_request = send_code_helper_.request_firebase_sms(token, G()->get_login_platform());
+  if (r_request.is_error()) {
+    return on_query_error(query_id, r_request.move_as_error());
+  }
-  start_net_query(NetQueryType::RequestFirebaseSms,
-                  G()->net_query_creator().create_unauth(send_code_helper_.request_firebase_sms(token)));
+  start_net_query(NetQueryType::RequestFirebaseSms, G()->net_query_creator().create_unauth(r_request.move_as_ok()));
-    send_code_helper_.on_sent_code(std::move(sent_code));
+    auto status = send_code_helper_.on_sent_code(std::move(sent_code), G()->get_login_platform());
+    if (status.is_error()) {
+      return on_current_query_error(std::move(status));
+    }""".splitlines()
    expected["td/telegram/AuthManager.cpp"] = old_auth[:split_idx] + auth_platform_delta + old_auth[split_idx:]

    # TGDirector 专用出口和初始化预设位于旧 Td 参数补丁之前。
    # 固定已审查的增删行，不放宽旧补丁检查，也不从当前工作区动态生成期望。
    profile_td_delta = r"""+  G()->set_login_platform(td_options_.login_platform);
+  // TGDirector doesn't consume traffic counters. Preset before manager creation, including on existing databases.
+  // Explicit preauthentication setOption requests below can override this preset for the current client.
+  option_manager_->set_option_boolean("disable_network_statistics", true);
+
-    case td_api::updateAccentColors::ID:
-    case td_api::updateEmojiChatThemes::ID:
-    case td_api::updateFavoriteStickers::ID:
+    // TGDirector discards these updates. Stop before callback delivery and JSON encoding;
+    // server updates and internal state have already been processed. Request results use send_result.
+    case td_api::updateFile::ID:
+    case td_api::updateChatAction::ID:
+    case td_api::updateUserStatus::ID:
+    case td_api::updateChatOnlineMemberCount::ID:
+    case td_api::updateStickerSet::ID:
-    case td_api::updateProfileAccentColors::ID:
+    case td_api::updateTrendingStickerSets::ID:
+    case td_api::updateFavoriteStickers::ID:
+    case td_api::updateChatBackground::ID:
+    case td_api::updateChatTheme::ID:
+    case td_api::updateDefaultBackground::ID:
+    case td_api::updateEmojiChatThemes::ID:
+    case td_api::updateChatAccentColors::ID:
+    case td_api::updateAccentColors::ID:
+    case td_api::updateProfileAccentColors::ID:
+    case td_api::updateStory::ID:
+    case td_api::updateStoryDeleted::ID:
+    case td_api::updateChatActiveStories::ID:
+    case td_api::updateStoryListChatCount::ID:
+    case td_api::updateStoryStealthMode::ID:
+      return;
-    case td_api::updateUserStatus::ID:
-    case td_api::updateTrendingStickerSets::ID: {
-      auto update = static_cast<const td_api::updateTrendingStickerSets *>(object.get());
-      auto sticker_sets = update->sticker_sets_.get();
-      VLOG(td_requests) << "Sending update: updateTrendingStickerSets { " << oneline(to_string(update->sticker_type_))
-                        << ", total_count = " << sticker_sets->total_count_
-                        << ", count = " << sticker_sets->sets_.size() << " }";
-      break;
-    }""".splitlines()
    session_td_delta = r"""+#include "td/telegram/net/AuthDataShared.h"
+#include <cstring>
+
+void Td::get_main_session_snapshot(Promise<ClientManager::MainSessionSnapshot> promise) {
+  if (close_flag_ != 0) {
+    return promise.set_error(Status::Error(404, "Client is closed"));
+  }
+  if (state_ != State::Run || auth_manager_ == nullptr || option_manager_ == nullptr ||
+      !auth_manager_->is_authorized()) {
+    return promise.set_error(Status::Error(401, "Not authorized"));
+  }
+  auto main_dc = G()->net_query_dispatcher().get_main_dc_id();
+  if (!main_dc.is_exact()) {
+    return promise.set_error(Status::Error(401, "Not authorized"));
+  }
+  auto auth_key = AuthDataShared::get_auth_key_for_dc(main_dc);
+  if (auth_key.empty() || !auth_key.auth_flag() || auth_key.key().size() != 256) {
+    return promise.set_error(Status::Error(401, "Not authorized"));
+  }
+  ClientManager::MainSessionSnapshot snapshot;
+  snapshot.main_dc_id = main_dc.get_raw_id();
+  snapshot.is_test_dc = G()->is_test_dc();
+  snapshot.my_id = option_manager_->get_option_integer("my_id");
+  std::memcpy(snapshot.auth_key.data(), auth_key.key().data(), snapshot.auth_key.size());
+  promise.set_value(std::move(snapshot));
+}
+""".splitlines()
    expected["td/telegram/Td.cpp"] = session_td_delta + profile_td_delta + expected["td/telegram/Td.cpp"]
    expected["td/telegram/Td.h"] = r"""+#include "td/telegram/Client.h"
+#include "td/telegram/LoginPlatform.h"
+    LoginPlatform login_platform = LoginPlatform::Native;
+  void get_main_session_snapshot(Promise<ClientManager::MainSessionSnapshot> promise);
+""".splitlines()
    expected["td/telegram/Global.h"] = r"""+#include "td/telegram/LoginPlatform.h"
+  void set_login_platform(LoginPlatform login_platform) {
+    login_platform_ = login_platform;
+  }
+  LoginPlatform get_login_platform() const {
+    return login_platform_;
+  }
+
+  LoginPlatform login_platform_{LoginPlatform::Native};""".splitlines()
    expected["td/telegram/LoginPlatform.h"] = r"""+#pragma once
+
+#include "td/utils/common.h"
+#include "td/utils/Slice.h"
+
+namespace td {
+
+enum class LoginPlatform : int32 { Native = 0, Android = 1, Ios = 2 };
+
+inline bool is_valid_login_platform(int32 value) {
+  return value == static_cast<int32>(LoginPlatform::Native) || value == static_cast<int32>(LoginPlatform::Android) ||
+         value == static_cast<int32>(LoginPlatform::Ios);
+}
+
+inline Slice login_platform_to_string(LoginPlatform platform) {
+  switch (platform) {
+    case LoginPlatform::Android:
+      return Slice("android");
+    case LoginPlatform::Ios:
+      return Slice("ios");
+    case LoginPlatform::Native:
+    default:
+      return Slice("native");
+  }
+}
+
+}  // namespace td""".splitlines()
    expected["td/telegram/MainSessionSnapshotWaiter.h"] = r"""+#pragma once
+
+#include "td/telegram/Client.h"
+
+#include "td/utils/common.h"
+#include "td/utils/FlatHashMap.h"
+#include "td/utils/Promise.h"
+#include "td/utils/Status.h"
+
+#include <atomic>
+#include <chrono>
+#include <condition_variable>
+#include <cstdint>
+#include <memory>
+#include <mutex>
+#include <utility>
+#include <vector>
+
+namespace td {
+
+class MainSessionSnapshotWaiter final {
+ public:
+  using Snapshot = ClientManager::MainSessionSnapshot;
+  using RequestId = ClientManager::SnapshotRequestId;
+
+  static constexpr int CODE_OK = 0;
+  static constexpr int CODE_UNAVAILABLE = -1;
+  static constexpr int CODE_NOT_AUTHORIZED = -2;
+  static constexpr int CODE_UNSUPPORTED = -3;
+  static constexpr int CODE_TIMEOUT = -4;
+  static constexpr int CODE_CANCELED = -5;
+
+  static void zero_auth_key(std::array<std::uint8_t, 256> &auth_key) {
+    volatile std::uint8_t *p = auth_key.data();
+    for (std::size_t i = 0; i < auth_key.size(); i++) {
+      p[i] = 0;
+    }
+  }
+
+  static void clear_snapshot_result(Result<Snapshot> &r_snapshot) {
+    if (r_snapshot.is_ok()) {
+      zero_auth_key(r_snapshot.ok_ref().auth_key);
+    }
+  }
+
+  std::pair<RequestId, Promise<Snapshot>> create_request() {
+    auto state = std::make_shared<State>();
+    RequestId request_id = 0;
+    {
+      std::lock_guard<std::mutex> lock(registry_mutex_);
+      request_id = next_request_id_++;
+      requests_.emplace(request_id, state);
+    }
+    auto scrubbed_counter = scrubbed_late_keys_;
+    auto promise = PromiseCreator::lambda([state, scrubbed_counter](Result<Snapshot> r_snapshot) mutable {
+      {
+        std::lock_guard<std::mutex> lock(state->mutex);
+        if (state->abandoned || state->canceled) {
+          if (r_snapshot.is_ok()) {
+            clear_snapshot_result(r_snapshot);
+            scrubbed_counter->fetch_add(1, std::memory_order_relaxed);
+          }
+          state->ready = true;
+          state->cv.notify_all();
+          return;
+        }
+        state->result = std::move(r_snapshot);
+        state->ready = true;
+      }
+      state->cv.notify_all();
+    });
+    return {request_id, std::move(promise)};
+  }
+
+  int wait(RequestId request_id, std::int32_t timeout_ms, Snapshot &out) {
+    out.main_dc_id = 0;
+    out.is_test_dc = false;
+    out.my_id = 0;
+    zero_auth_key(out.auth_key);
+
+    if (request_id <= 0) {
+      return CODE_UNAVAILABLE;
+    }
+
+    std::shared_ptr<State> state;
+    {
+      std::lock_guard<std::mutex> lock(registry_mutex_);
+      auto it = requests_.find(request_id);
+      if (it == requests_.end()) {
+        return CODE_UNAVAILABLE;
+      }
+      state = it->second;
+    }
+
+    int code = CODE_UNAVAILABLE;
+    bool claimed = false;
+    {
+      std::unique_lock<std::mutex> lock(state->mutex);
+      if (state->wait_claimed) {
+        return CODE_UNAVAILABLE;
+      }
+      state->wait_claimed = true;
+      claimed = true;
+
+      if (!state->ready && !state->canceled && timeout_ms > 0) {
+        state->cv.wait_for(lock, std::chrono::milliseconds(timeout_ms),
+                           [&] { return state->ready || state->canceled; });
+      }
+
+      if (state->canceled) {
+        state->abandoned = true;
+        if (state->result.is_ok()) {
+          clear_snapshot_result(state->result);
+          scrubbed_late_keys_->fetch_add(1, std::memory_order_relaxed);
+        }
+        code = CODE_CANCELED;
+      } else if (!state->ready) {
+        state->abandoned = true;
+        code = CODE_TIMEOUT;
+      } else {
+        auto r_snapshot = std::move(state->result);
+        clear_snapshot_result(state->result);
+        if (r_snapshot.is_error()) {
+          code = r_snapshot.error().code() == 401 ? CODE_NOT_AUTHORIZED : CODE_UNAVAILABLE;
+        } else {
+          out = r_snapshot.move_as_ok();
+          clear_snapshot_result(r_snapshot);
+          code = CODE_OK;
+        }
+      }
+    }
+
+    if (claimed) {
+      std::lock_guard<std::mutex> lock(registry_mutex_);
+      requests_.erase(request_id);
+    }
+    return code;
+  }
+
+  void cancel(RequestId request_id) {
+    if (request_id <= 0) {
+      return;
+    }
+    std::shared_ptr<State> state;
+    {
+      std::lock_guard<std::mutex> lock(registry_mutex_);
+      auto it = requests_.find(request_id);
+      if (it == requests_.end()) {
+        return;
+      }
+      state = it->second;
+    }
+    {
+      std::lock_guard<std::mutex> lock(state->mutex);
+      state->canceled = true;
+      state->abandoned = true;
+      if (state->result.is_ok()) {
+        clear_snapshot_result(state->result);
+        scrubbed_late_keys_->fetch_add(1, std::memory_order_relaxed);
+      }
+    }
+    state->cv.notify_all();
+  }
+
+  void cancel_and_discard(RequestId request_id) {
+    if (request_id <= 0) {
+      return;
+    }
+    std::shared_ptr<State> state;
+    {
+      std::lock_guard<std::mutex> lock(registry_mutex_);
+      auto it = requests_.find(request_id);
+      if (it == requests_.end()) {
+        return;
+      }
+      state = std::move(it->second);
+      requests_.erase(it);
+    }
+    {
+      std::lock_guard<std::mutex> lock(state->mutex);
+      state->canceled = true;
+      state->abandoned = true;
+      if (state->result.is_ok()) {
+        clear_snapshot_result(state->result);
+        scrubbed_late_keys_->fetch_add(1, std::memory_order_relaxed);
+      }
+    }
+    state->cv.notify_all();
+  }
+
+  void cancel_all() {
+    std::vector<std::shared_ptr<State>> pending;
+    {
+      std::lock_guard<std::mutex> lock(registry_mutex_);
+      pending.reserve(requests_.size());
+      for (auto &it : requests_) {
+        pending.push_back(std::move(it.second));
+      }
+      requests_.clear();
+    }
+    for (auto &state : pending) {
+      {
+        std::lock_guard<std::mutex> lock(state->mutex);
+        state->canceled = true;
+        state->abandoned = true;
+        if (state->result.is_ok()) {
+          clear_snapshot_result(state->result);
+          scrubbed_late_keys_->fetch_add(1, std::memory_order_relaxed);
+        }
+      }
+      state->cv.notify_all();
+    }
+  }
+
+  std::size_t pending_count() const {
+    std::lock_guard<std::mutex> lock(registry_mutex_);
+    return requests_.size();
+  }
+
+  std::size_t scrubbed_key_count() const {
+    return scrubbed_late_keys_->load(std::memory_order_relaxed);
+  }
+
+ private:
+  struct State {
+    std::mutex mutex;
+    std::condition_variable cv;
+    bool ready = false;
+    bool canceled = false;
+    bool abandoned = false;
+    bool wait_claimed = false;
+    Result<Snapshot> result;
+  };
+
+  mutable std::mutex registry_mutex_;
+  RequestId next_request_id_ = 1;
+  FlatHashMap<RequestId, std::shared_ptr<State>> requests_;
+  std::shared_ptr<std::atomic<std::size_t>> scrubbed_late_keys_ = std::make_shared<std::atomic<std::size_t>>(0);
+};
+
+}  // namespace td""".splitlines()
    expected["td/telegram/OptionManager.cpp"] = r"""+#include "td/telegram/LoginPlatform.h"
+    case 'l':
+      if (name == "login_platform") {
+        return promise.set_value(
+            td_api::make_object<td_api::optionValueString>(login_platform_to_string(G()->get_login_platform()).str()));
+      }
+      break;""".splitlines()
    expected["td/telegram/PhoneNumberManager.cpp"] = r"""-  send_code_helper_.on_sent_code(std::move(sent_code));
+  TRY_STATUS_PROMISE(promise, send_code_helper_.on_sent_code(std::move(sent_code), G()->get_login_platform()));
-  td_->create_handler<RequestFirebaseSmsQuery>(std::move(promise))->send(send_code_helper_.request_firebase_sms(token));
+  TRY_RESULT_PROMISE(promise, request, send_code_helper_.request_firebase_sms(token, G()->get_login_platform()));
+  td_->create_handler<RequestFirebaseSmsQuery>(std::move(promise))->send(std::move(request));""".splitlines()
    expected["td/telegram/SendCodeHelper.h"] = r"""+#include "td/telegram/LoginPlatform.h"
-  void on_sent_code(telegram_api::object_ptr<telegram_api::auth_sentCode> sent_code);
+  Status on_sent_code(telegram_api::object_ptr<telegram_api::auth_sentCode> sent_code,
+                      LoginPlatform login_platform = LoginPlatform::Native);
-  telegram_api::auth_requestFirebaseSms request_firebase_sms(const string &token);
+  Result<telegram_api::auth_requestFirebaseSms> request_firebase_sms(
+      const string &token, LoginPlatform login_platform = LoginPlatform::Native);
+  string ios_device_token_;
+  void update_ios_device_token(const Settings &settings);
+
-  static AuthenticationCodeInfo get_sent_authentication_code_info(
-      tl_object_ptr<telegram_api::auth_SentCodeType> &&sent_code_type_ptr);
+  static Result<AuthenticationCodeInfo> get_sent_authentication_code_info(
+      tl_object_ptr<telegram_api::auth_SentCodeType> &&sent_code_type_ptr, LoginPlatform login_platform);""".splitlines()
    expected["td/telegram/SendCodeHelper.cpp"] = r"""-void SendCodeHelper::on_sent_code(telegram_api::object_ptr<telegram_api::auth_sentCode> sent_code) {
+Status SendCodeHelper::on_sent_code(telegram_api::object_ptr<telegram_api::auth_sentCode> sent_code,
+                                    LoginPlatform login_platform) {
+  TRY_RESULT(sent_code_info, get_sent_authentication_code_info(std::move(sent_code->type_), login_platform));
-  sent_code_info_ = get_sent_authentication_code_info(std::move(sent_code->type_));
+  sent_code_info_ = std::move(sent_code_info);
+  return Status::OK();
+void SendCodeHelper::update_ios_device_token(const Settings &settings) {
+  ios_device_token_.clear();
+  if (settings != nullptr && settings->firebase_authentication_settings_ != nullptr &&
+      settings->firebase_authentication_settings_->get_id() == td_api::firebaseAuthenticationSettingsIos::ID) {
+    ios_device_token_ =
+        static_cast<const td_api::firebaseAuthenticationSettingsIos *>(settings->firebase_authentication_settings_.get())
+            ->device_token_;
+  }
+}
+
+  update_ios_device_token(settings);
-telegram_api::auth_requestFirebaseSms SendCodeHelper::request_firebase_sms(const string &token) {
+Result<telegram_api::auth_requestFirebaseSms> SendCodeHelper::request_firebase_sms(const string &token,
+                                                                                   LoginPlatform login_platform) {
+  switch (login_platform) {
+    case LoginPlatform::Android:
+      if (token.empty()) {
+        return Status::Error(400, "Token must be non-empty");
+      }
+      if (sent_code_info_.type == AuthenticationCodeInfo::Type::FirebaseAndroidSafetyNet) {
+        safety_net_token = token;
+      } else if (sent_code_info_.type == AuthenticationCodeInfo::Type::FirebaseAndroidPlayIntegrity) {
+        play_integrity_token = token;
+      } else {
+        return Status::Error(400, "Firebase SMS challenge is not active for Android");
+      }
+      break;
+    case LoginPlatform::Ios:
+      if (token.empty()) {
+        return Status::Error(400, "Token must be non-empty");
+      }
+      if (!ios_device_token_.empty() && token == ios_device_token_) {
+        return Status::Error(400, "Device token must not be used as iOS push secret");
+      }
+      if (sent_code_info_.type == AuthenticationCodeInfo::Type::FirebaseIos) {
+        ios_push_secret = token;
+      } else {
+        return Status::Error(400, "Firebase SMS challenge is not active for iOS");
+      }
+      break;
+    case LoginPlatform::Native:
+    default:
-  if (sent_code_info_.type == AuthenticationCodeInfo::Type::FirebaseAndroidSafetyNet) {
-    safety_net_token = token;
-  } else if (sent_code_info_.type == AuthenticationCodeInfo::Type::FirebaseAndroidPlayIntegrity) {
-    play_integrity_token = token;
-  }
+      if (sent_code_info_.type == AuthenticationCodeInfo::Type::FirebaseAndroidSafetyNet) {
+        safety_net_token = token;
+      } else if (sent_code_info_.type == AuthenticationCodeInfo::Type::FirebaseAndroidPlayIntegrity) {
+        play_integrity_token = token;
+      }
-  if (sent_code_info_.type == AuthenticationCodeInfo::Type::FirebaseIos) {
-    ios_push_secret = token;
-  }
+      if (sent_code_info_.type == AuthenticationCodeInfo::Type::FirebaseIos) {
+        ios_push_secret = token;
+      }
+      break;
+  }
+  update_ios_device_token(settings);
+  update_ios_device_token(settings);
+  update_ios_device_token(settings);
-SendCodeHelper::AuthenticationCodeInfo SendCodeHelper::get_sent_authentication_code_info(
-    tl_object_ptr<telegram_api::auth_SentCodeType> &&sent_code_type_ptr) {
+Result<SendCodeHelper::AuthenticationCodeInfo> SendCodeHelper::get_sent_authentication_code_info(
+    tl_object_ptr<telegram_api::auth_SentCodeType> &&sent_code_type_ptr, LoginPlatform login_platform) {
+      switch (login_platform) {
+        case LoginPlatform::Android:
+          if (!code_type->nonce_.empty()) {
+            return AuthenticationCodeInfo{AuthenticationCodeInfo::Type::FirebaseAndroidSafetyNet, code_type->length_,
+                                          code_type->nonce_.as_slice().str()};
+          }
+          if (!code_type->play_integrity_nonce_.empty()) {
+            return AuthenticationCodeInfo{AuthenticationCodeInfo::Type::FirebaseAndroidPlayIntegrity,
+                                          code_type->length_, code_type->play_integrity_nonce_.as_slice().str(), 0,
+                                          code_type->play_integrity_project_id_};
+          }
+          return Status::Error(400, "Unsupported Firebase authentication challenge for Android");
+        case LoginPlatform::Ios:
+          if (!code_type->receipt_.empty()) {
+            return AuthenticationCodeInfo{AuthenticationCodeInfo::Type::FirebaseIos, code_type->length_,
+                                          std::move(code_type->receipt_), code_type->push_timeout_};
+          }
+          return Status::Error(400, "Unsupported Firebase authentication challenge for iOS");
+        case LoginPlatform::Native:
+        default:
-      if (!code_type->nonce_.empty()) {
-        return AuthenticationCodeInfo{AuthenticationCodeInfo::Type::FirebaseAndroidSafetyNet, code_type->length_,
-                                      code_type->nonce_.as_slice().str()};
-      }
-      if (!code_type->play_integrity_nonce_.empty()) {
-        return AuthenticationCodeInfo{AuthenticationCodeInfo::Type::FirebaseAndroidPlayIntegrity, code_type->length_,
-                                      code_type->play_integrity_nonce_.as_slice().str(), 0,
-                                      code_type->play_integrity_project_id_};
-      }
+          if (!code_type->nonce_.empty()) {
+            return AuthenticationCodeInfo{AuthenticationCodeInfo::Type::FirebaseAndroidSafetyNet, code_type->length_,
+                                          code_type->nonce_.as_slice().str()};
+          }
+          if (!code_type->play_integrity_nonce_.empty()) {
+            return AuthenticationCodeInfo{AuthenticationCodeInfo::Type::FirebaseAndroidPlayIntegrity,
+                                          code_type->length_, code_type->play_integrity_nonce_.as_slice().str(), 0,
+                                          code_type->play_integrity_project_id_};
+          }
-      if (!code_type->receipt_.empty()) {
-        return AuthenticationCodeInfo{AuthenticationCodeInfo::Type::FirebaseIos, code_type->length_,
-                                      std::move(code_type->receipt_), code_type->push_timeout_};
-      }
+          if (!code_type->receipt_.empty()) {
+            return AuthenticationCodeInfo{AuthenticationCodeInfo::Type::FirebaseIos, code_type->length_,
+                                          std::move(code_type->receipt_), code_type->push_timeout_};
+          }
-      return AuthenticationCodeInfo{AuthenticationCodeInfo::Type::Sms, code_type->length_, ""};
+          return AuthenticationCodeInfo{AuthenticationCodeInfo::Type::Sms, code_type->length_, ""};
+      }""".splitlines()
    expected["td/telegram/Client.h"] = r"""+#include <array>
+  /**
+   * Explicit immutable per-client login platform.
+   */
+  enum class LoginPlatform : std::int32_t { Native = 0, Android = 1, Ios = 2 };
+
+  /**
+   * Returns an opaque identifier of a new TDLib instance bound to an explicit immutable login platform.
+   * Returns 0 if login_platform is invalid.
+   */
+  ClientId create_client_id(LoginPlatform login_platform);
+
+  /**
+   * In-memory snapshot of a client's active main authorized session.
+   */
+  struct MainSessionSnapshot {
+    std::int32_t main_dc_id = 0;
+    bool is_test_dc = false;
+    std::int64_t my_id = 0;
+    std::array<std::uint8_t, 256> auth_key{};
+  };
+
+  /**
+   * Request identifier for a bounded/cancellable main session snapshot operation.
+   */
+  using SnapshotRequestId = std::int64_t;
+
+  /**
+   * Synchronously reads an in-memory snapshot of the client's active main authorized session without touching td.binlog.
+   * Bounded by a default timeout (30000 ms).
+   * Returns 0 on success, -1 if client_id is invalid/inactive/closed, -2 if not authorized, -3 if unsupported,
+   * -4 on timeout, -5 if canceled.
+   */
+  int get_main_session_snapshot(ClientId client_id, MainSessionSnapshot &out);
+
+  /**
+   * Synchronously reads an in-memory snapshot bounded by timeout_ms milliseconds.
+   */
+  int get_main_session_snapshot(ClientId client_id, std::int32_t timeout_ms, MainSessionSnapshot &out);
+
+  /**
+   * Starts an asynchronous in-memory main session snapshot request.
+   * Returns a positive request_id on success, or a negative error code (-1 unavailable, -3 unsupported).
+   */
+  SnapshotRequestId start_main_session_snapshot(ClientId client_id);
+
+  /**
+   * Waits up to timeout_ms milliseconds for request_id (or until canceled). Always consumes request_id.
+   * Returns 0 on success, -1 unavailable/invalid, -2 not authorized, -3 unsupported, -4 timeout, -5 canceled.
+   */
+  int wait_main_session_snapshot(SnapshotRequestId request_id, std::int32_t timeout_ms, MainSessionSnapshot &out);
+
+  /**
+   * Cancels an in-flight snapshot request and wakes any waiter immediately.
+   * Safe to call concurrently with or after wait_main_session_snapshot.
+   */
+  void cancel_main_session_snapshot(SnapshotRequestId request_id);
+
+  /**
+   * Cancels and discards a snapshot request without copying any result (e.g. invalid out buffer).
+   */
+  void discard_main_session_snapshot(SnapshotRequestId request_id);
+""".splitlines()
    expected["td/telegram/Client.cpp"] = r"""+#include "td/telegram/LoginPlatform.h"
+#include "td/telegram/MainSessionSnapshotWaiter.h"
+#include "td/utils/Promise.h"
+#include <condition_variable>
+static bool to_internal_login_platform(ClientManager::LoginPlatform platform, LoginPlatform &out) {
+  auto raw = static_cast<int32>(platform);
+  if (!is_valid_login_platform(raw)) {
+    return false;
+  }
+  out = static_cast<LoginPlatform>(raw);
+  return true;
+}
+
+    return create_client_id(ClientManager::LoginPlatform::Native);
+  }
+
+  ClientId create_client_id(ClientManager::LoginPlatform login_platform) {
+    ::td::LoginPlatform internal_platform;
+    if (!to_internal_login_platform(login_platform, internal_platform)) {
+      return 0;
+    }
-    pending_clients_.insert(client_id);
+    pending_clients_.emplace(client_id, internal_platform);
-    if (pending_clients_.erase(client_id) != 0) {
+    auto pending_it = pending_clients_.find(client_id);
+    if (pending_it != pending_clients_.end()) {
+      auto login_platform = pending_it->second;
+      pending_clients_.erase(pending_it);
-      tds_[client_id] =
-          concurrent_scheduler_->create_actor_unsafe<Td>(0, "Td", receiver_.create_callback(client_id), options_);
+      auto td_options = options_;
+      td_options.login_platform = login_platform;
+      tds_[client_id] = concurrent_scheduler_->create_actor_unsafe<Td>(0, "Td", receiver_.create_callback(client_id),
+                                                                       std::move(td_options));
+  int get_main_session_snapshot(ClientId client_id, std::int32_t timeout_ms, ClientManager::MainSessionSnapshot &out) {
+    return -3;
+  }
+
+  ClientManager::SnapshotRequestId start_main_session_snapshot(ClientId client_id) {
+    return -3;
+  }
+
+  int wait_main_session_snapshot(ClientManager::SnapshotRequestId request_id, std::int32_t timeout_ms,
+                                 ClientManager::MainSessionSnapshot &out) {
+    return -3;
+  }
+
+  void cancel_main_session_snapshot(ClientManager::SnapshotRequestId request_id) {
+  }
+
+  void discard_main_session_snapshot(ClientManager::SnapshotRequestId request_id) {
+  }
+
-  FlatHashSet<int32> pending_clients_;
+  FlatHashMap<int32, ::td::LoginPlatform> pending_clients_;
-  void create(int32 td_id, unique_ptr<TdCallback> callback) {
+  void create(int32 td_id, unique_ptr<TdCallback> callback, LoginPlatform login_platform) {
-    td = create_actor<Td>("Td", std::move(callback), options_);
+    auto options = options_;
+    options.login_platform = login_platform;
+    td = create_actor<Td>("Td", std::move(callback), std::move(options));
+  void get_main_session_snapshot(ClientManager::ClientId client_id,
+                                 Promise<ClientManager::MainSessionSnapshot> promise) {
+    auto it = tds_.find(client_id);
+    if (it == tds_.end() || it->second.empty()) {
+      return promise.set_error(Status::Error(404, "Client is closed"));
+    }
+    send_closure(it->second, &Td::get_main_session_snapshot, std::move(promise));
+  }
+
-  void create(int32 td_id, unique_ptr<TdCallback> callback) {
+  void create(int32 td_id, unique_ptr<TdCallback> callback, LoginPlatform login_platform = LoginPlatform::Native) {
-    send_closure(multi_td_, &MultiTd::create, td_id, std::move(callback));
+    send_closure(multi_td_, &MultiTd::create, td_id, std::move(callback), login_platform);
+  void start_main_session_snapshot(ClientManager::ClientId client_id,
+                                   Promise<ClientManager::MainSessionSnapshot> promise) {
+    auto guard = concurrent_scheduler_->get_send_guard();
+    send_closure(multi_td_, &MultiTd::get_main_session_snapshot, client_id, std::move(promise));
+  }
+
+    return create_client_id(ClientManager::LoginPlatform::Native);
+  }
+
+  ClientId create_client_id(ClientManager::LoginPlatform login_platform) {
+    ::td::LoginPlatform internal_platform;
+    if (!to_internal_login_platform(login_platform, internal_platform)) {
+      return 0;
+    }
-      impls_[client_id];  // create empty MultiImplInfo
+      impls_[client_id].login_platform = internal_platform;
-        it->second.impl->create(client_id, receiver_.create_callback(client_id));
+        it->second.impl->create(client_id, receiver_.create_callback(client_id), it->second.login_platform);
+  ClientManager::SnapshotRequestId start_main_session_snapshot(ClientId client_id) {
+    if (ExitGuard::is_exited() || !MultiImpl::is_valid_client_id(client_id)) {
+      return MainSessionSnapshotWaiter::CODE_UNAVAILABLE;
+    }
+    std::shared_ptr<MultiImpl> impl;
+    {
+      auto lock = impls_mutex_.lock_read();
+      auto it = impls_.find(client_id);
+      if (it == impls_.end() || it->second.is_closed || it->second.impl == nullptr) {
+        return MainSessionSnapshotWaiter::CODE_UNAVAILABLE;
+      }
+      impl = it->second.impl;
+    }
+    auto req = snapshot_waiter_.create_request();
+    impl->start_main_session_snapshot(client_id, std::move(req.second));
+    return req.first;
+  }
+
+  int wait_main_session_snapshot(ClientManager::SnapshotRequestId request_id, std::int32_t timeout_ms,
+                                 ClientManager::MainSessionSnapshot &out) {
+    return snapshot_waiter_.wait(request_id, timeout_ms, out);
+  }
+
+  void cancel_main_session_snapshot(ClientManager::SnapshotRequestId request_id) {
+    snapshot_waiter_.cancel(request_id);
+  }
+
+  void discard_main_session_snapshot(ClientManager::SnapshotRequestId request_id) {
+    snapshot_waiter_.cancel_and_discard(request_id);
+  }
+
+  int get_main_session_snapshot(ClientId client_id, std::int32_t timeout_ms, ClientManager::MainSessionSnapshot &out) {
+    auto request_id = start_main_session_snapshot(client_id);
+    if (request_id <= 0) {
+      out.main_dc_id = 0;
+      out.is_test_dc = false;
+      out.my_id = 0;
+      MainSessionSnapshotWaiter::zero_auth_key(out.auth_key);
+      return static_cast<int>(request_id);
+    }
+    return wait_main_session_snapshot(request_id, timeout_ms, out);
+  }
+
+    snapshot_waiter_.cancel_all();
+    ::td::LoginPlatform login_platform = ::td::LoginPlatform::Native;
+  MainSessionSnapshotWaiter snapshot_waiter_;
+ClientManager::ClientId ClientManager::create_client_id(LoginPlatform login_platform) {
+  return impl_->create_client_id(login_platform);
+}
+
+int ClientManager::get_main_session_snapshot(ClientId client_id, MainSessionSnapshot &out) {
+  static constexpr std::int32_t DEFAULT_MAIN_SESSION_SNAPSHOT_TIMEOUT_MS = 30000;
+  return impl_->get_main_session_snapshot(client_id, DEFAULT_MAIN_SESSION_SNAPSHOT_TIMEOUT_MS, out);
+}
+
+int ClientManager::get_main_session_snapshot(ClientId client_id, std::int32_t timeout_ms, MainSessionSnapshot &out) {
+  return impl_->get_main_session_snapshot(client_id, timeout_ms, out);
+}
+
+ClientManager::SnapshotRequestId ClientManager::start_main_session_snapshot(ClientId client_id) {
+  return impl_->start_main_session_snapshot(client_id);
+}
+
+int ClientManager::wait_main_session_snapshot(SnapshotRequestId request_id, std::int32_t timeout_ms,
+                                              MainSessionSnapshot &out) {
+  return impl_->wait_main_session_snapshot(request_id, timeout_ms, out);
+}
+
+void ClientManager::cancel_main_session_snapshot(SnapshotRequestId request_id) {
+  impl_->cancel_main_session_snapshot(request_id);
+}
+
+void ClientManager::discard_main_session_snapshot(SnapshotRequestId request_id) {
+  impl_->discard_main_session_snapshot(request_id);
+}
+""".splitlines()
    expected["td/telegram/ClientJson.h"] = r"""+int json_create_client_id_with_platform(ClientManager::LoginPlatform login_platform);
+""".splitlines()
    expected["td/telegram/ClientJson.cpp"] = r"""+int json_create_client_id_with_platform(ClientManager::LoginPlatform login_platform) {
+  return static_cast<int>(get_manager()->create_client_id(login_platform));
+}
+""".splitlines()
    expected["td/telegram/td_json_client.h"] = r"""+#include <stdint.h>
+
+/**
+ * Explicit immutable per-client login platform values for td_create_client_id_with_platform.
+ */
+enum {
+  TD_LOGIN_PLATFORM_NATIVE = 0,
+  TD_LOGIN_PLATFORM_ANDROID = 1,
+  TD_LOGIN_PLATFORM_IOS = 2
+};
+
+/**
+ * Returns an opaque identifier of a new TDLib instance bound to an explicit immutable login platform.
+ * Returns 0 if platform is not one of TD_LOGIN_PLATFORM_NATIVE, TD_LOGIN_PLATFORM_ANDROID, or TD_LOGIN_PLATFORM_IOS.
+ */
+TDJSON_EXPORT int td_create_client_id_with_platform(int platform);
+
+/**
+ * In-memory snapshot of a client's active main authorized session.
+ */
+typedef struct td_main_session_snapshot {
+  int32_t main_dc_id;
+  int32_t is_test_dc;
+  int64_t my_id;
+  uint8_t auth_key[256];
+} td_main_session_snapshot;
+
+/**
+ * Status codes returned by main session snapshot functions.
+ */
+enum {
+  TD_MAIN_SESSION_SNAPSHOT_OK = 0,
+  TD_MAIN_SESSION_SNAPSHOT_UNAVAILABLE = -1,
+  TD_MAIN_SESSION_SNAPSHOT_NOT_AUTHORIZED = -2,
+  TD_MAIN_SESSION_SNAPSHOT_UNSUPPORTED = -3,
+  TD_MAIN_SESSION_SNAPSHOT_TIMEOUT = -4,
+  TD_MAIN_SESSION_SNAPSHOT_CANCELED = -5
+};
+
+/**
+ * Synchronously reads an in-memory snapshot of the client's active main authorized session without touching td.binlog.
+ * Bounded by a default timeout (30000 ms).
+ * Returns 0 on success, -1 if client_id/out is invalid or client is inactive/closed, -2 if not authorized,
+ * -3 if unsupported, -4 on timeout, -5 if canceled.
+ */
+TDJSON_EXPORT int td_get_main_session_snapshot(int client_id, td_main_session_snapshot *out);
+
+/**
+ * Starts an asynchronous in-memory main session snapshot request for client_id.
+ * Returns a positive request_id on success, or a negative TD_MAIN_SESSION_SNAPSHOT_* error code immediately.
+ */
+TDJSON_EXPORT int64_t td_start_main_session_snapshot(int client_id);
+
+/**
+ * Waits up to timeout_ms milliseconds for a snapshot request started by td_start_main_session_snapshot.
+ * Can be woken early by td_cancel_main_session_snapshot from another thread.
+ * Always consumes request_id before returning.
+ * Returns TD_MAIN_SESSION_SNAPSHOT_OK (0) on success or a negative TD_MAIN_SESSION_SNAPSHOT_* error code.
+ */
+TDJSON_EXPORT int td_wait_main_session_snapshot(int64_t request_id, int32_t timeout_ms,
+                                                td_main_session_snapshot *out);
+
+/**
+ * Cancels an in-flight snapshot request started by td_start_main_session_snapshot and wakes any waiter immediately.
+ * Safe to call concurrently with or after td_wait_main_session_snapshot.
+ */
+TDJSON_EXPORT void td_cancel_main_session_snapshot(int64_t request_id);
+""".splitlines()
    expected["td/telegram/td_json_client.cpp"] = r"""+#include <cstring>
+
+int td_create_client_id_with_platform(int platform) {
+  switch (platform) {
+    case TD_LOGIN_PLATFORM_NATIVE:
+      return td::json_create_client_id_with_platform(td::ClientManager::LoginPlatform::Native);
+    case TD_LOGIN_PLATFORM_ANDROID:
+      return td::json_create_client_id_with_platform(td::ClientManager::LoginPlatform::Android);
+    case TD_LOGIN_PLATFORM_IOS:
+      return td::json_create_client_id_with_platform(td::ClientManager::LoginPlatform::Ios);
+    default:
+      return 0;
+  }
+}
+
+
+static void zero_snapshot_auth_key(std::array<std::uint8_t, 256> &auth_key) {
+  volatile std::uint8_t *p = auth_key.data();
+  for (std::size_t i = 0; i < auth_key.size(); i++) {
+    p[i] = 0;
+  }
+}
+
+int td_get_main_session_snapshot(int client_id, td_main_session_snapshot *out) {
+  if (out == nullptr) {
+    return TD_MAIN_SESSION_SNAPSHOT_UNAVAILABLE;
+  }
+  std::memset(out, 0, sizeof(*out));
+  td::ClientManager::MainSessionSnapshot snapshot;
+  int code = td::ClientManager::get_manager_singleton()->get_main_session_snapshot(client_id, snapshot);
+  if (code != 0) {
+    zero_snapshot_auth_key(snapshot.auth_key);
+    return code;
+  }
+  out->main_dc_id = snapshot.main_dc_id;
+  out->is_test_dc = snapshot.is_test_dc ? 1 : 0;
+  out->my_id = snapshot.my_id;
+  std::memcpy(out->auth_key, snapshot.auth_key.data(), sizeof(out->auth_key));
+  zero_snapshot_auth_key(snapshot.auth_key);
+  return TD_MAIN_SESSION_SNAPSHOT_OK;
+}
+
+int64_t td_start_main_session_snapshot(int client_id) {
+  return td::ClientManager::get_manager_singleton()->start_main_session_snapshot(client_id);
+}
+
+int td_wait_main_session_snapshot(int64_t request_id, int32_t timeout_ms, td_main_session_snapshot *out) {
+  if (out == nullptr) {
+    td::ClientManager::get_manager_singleton()->discard_main_session_snapshot(request_id);
+    return TD_MAIN_SESSION_SNAPSHOT_UNAVAILABLE;
+  }
+  std::memset(out, 0, sizeof(*out));
+  td::ClientManager::MainSessionSnapshot snapshot;
+  int code = td::ClientManager::get_manager_singleton()->wait_main_session_snapshot(request_id, timeout_ms, snapshot);
+  if (code != 0) {
+    zero_snapshot_auth_key(snapshot.auth_key);
+    return code;
+  }
+  out->main_dc_id = snapshot.main_dc_id;
+  out->is_test_dc = snapshot.is_test_dc ? 1 : 0;
+  out->my_id = snapshot.my_id;
+  std::memcpy(out->auth_key, snapshot.auth_key.data(), sizeof(out->auth_key));
+  zero_snapshot_auth_key(snapshot.auth_key);
+  return TD_MAIN_SESSION_SNAPSHOT_OK;
+}
+
+void td_cancel_main_session_snapshot(int64_t request_id) {
+  td::ClientManager::get_manager_singleton()->cancel_main_session_snapshot(request_id);
+}""".splitlines()
    # NetQueryDispatcher 在保留原有强制 PFS 补丁的基础上，按运行时每 client LoginPlatform 启用 NetQueryVerifier 并严格隔离平台前缀。
    old_dispatcher = expected["td/telegram/net/NetQueryDispatcher.cpp"]
    dispatcher_before_pfs = r"""+static bool is_verification_enabled(LoginPlatform login_platform) {
+  switch (login_platform) {
+    case LoginPlatform::Android:
+    case LoginPlatform::Ios:
+      return true;
+    case LoginPlatform::Native:
+    default:
+#if TD_ANDROID || TD_DARWIN_IOS || TD_DARWIN_VISION_OS || TD_DARWIN_WATCH_OS || TD_TEST_VERIFICATION
+      return true;
+#else
+      return false;
+#endif
+  }
+}
+
-#if TD_ANDROID || TD_DARWIN_IOS || TD_DARWIN_VISION_OS || TD_DARWIN_WATCH_OS || TD_TEST_VERIFICATION
-      Slice captcha_prefix = "RECAPTCHA_CHECK_";
-      if (begins_with(net_query->error().message(), captcha_prefix)) {
-        net_query->debug("sent to NetQueryVerifier");
-        std::lock_guard<std::mutex> guard(mutex_);
-        if (check_stop_flag(net_query)) {
-          return;
-        }
-        auto parameters = net_query->error().message().substr(captcha_prefix.size());
-        string action;
-        string recaptcha_key_id;
-        for (std::size_t i = 0; i + 1 < parameters.size(); i++) {
-          if (parameters[i] == '_' && parameters[i + 1] == '_') {
-            action = parameters.substr(0, i).str();
-            recaptcha_key_id = parameters.substr(i + 2).str();
+      auto login_platform = G()->get_login_platform();
+      if (is_verification_enabled(login_platform)) {
+        Slice captcha_prefix = "RECAPTCHA_CHECK_";
+        if (begins_with(net_query->error().message(), captcha_prefix)) {
+          net_query->debug("sent to NetQueryVerifier");
+          std::lock_guard<std::mutex> guard(mutex_);
+          if (check_stop_flag(net_query)) {
+            return;
+          }
+          auto parameters = net_query->error().message().substr(captcha_prefix.size());
+          string action;
+          string recaptcha_key_id;
+          for (std::size_t i = 0; i + 1 < parameters.size(); i++) {
+            if (parameters[i] == '_' && parameters[i + 1] == '_') {
+              action = parameters.substr(0, i).str();
+              recaptcha_key_id = parameters.substr(i + 2).str();
+            }
+          return send_closure_later(verifier_, &NetQueryVerifier::check_recaptcha, std::move(net_query),
+                                    std::move(action), std::move(recaptcha_key_id));
-        return send_closure_later(verifier_, &NetQueryVerifier::check_recaptcha, std::move(net_query),
-                                  std::move(action), std::move(recaptcha_key_id));
-      }
+        Slice prefix;
+        auto verification_type = NetQueryVerifier::VerificationType::PlayIntegrity;
+        switch (login_platform) {
+          case LoginPlatform::Android:
+            prefix = Slice("INTEGRITY_CHECK_CLASSIC_");
+            verification_type = NetQueryVerifier::VerificationType::PlayIntegrity;
+            break;
+          case LoginPlatform::Ios:
+            prefix = Slice("APNS_VERIFY_CHECK_");
+            verification_type = NetQueryVerifier::VerificationType::ApnsSecret;
+            break;
+          case LoginPlatform::Native:
+          default:
-      Slice prefix("INTEGRITY_CHECK_CLASSIC_");
+            prefix = Slice("INTEGRITY_CHECK_CLASSIC_");
+            verification_type = NetQueryVerifier::VerificationType::PlayIntegrity;
-      Slice prefix("APNS_VERIFY_CHECK_");
+            prefix = Slice("APNS_VERIFY_CHECK_");
+            verification_type = NetQueryVerifier::VerificationType::ApnsSecret;
-      if (begins_with(net_query->error().message(), prefix)) {
-        net_query->debug("sent to NetQueryVerifier");
-        std::lock_guard<std::mutex> guard(mutex_);
-        if (check_stop_flag(net_query)) {
-          return;
+            break;
+        }
+        if (begins_with(net_query->error().message(), prefix)) {
+          net_query->debug("sent to NetQueryVerifier");
+          std::lock_guard<std::mutex> guard(mutex_);
+          if (check_stop_flag(net_query)) {
+            return;
+          }
+          string nonce = net_query->error().message().substr(prefix.size()).str();
+          return send_closure_later(verifier_, &NetQueryVerifier::verify, std::move(net_query), std::move(nonce),
+                                    verification_type);
-        string nonce = net_query->error().message().substr(prefix.size()).str();
-        return send_closure_later(verifier_, &NetQueryVerifier::verify, std::move(net_query), std::move(nonce));
-#endif""".splitlines()
    dispatcher_after_pfs = r"""-#if TD_ANDROID || TD_DARWIN_IOS || TD_DARWIN_VISION_OS || TD_DARWIN_WATCH_OS || TD_TEST_VERIFICATION
-  verifier_ = create_actor<NetQueryVerifier>("NetQueryVerifier", create_reference());
-#endif
+  if (is_verification_enabled(G()->get_login_platform())) {
+    verifier_ = create_actor<NetQueryVerifier>("NetQueryVerifier", create_reference());
+  }
+  std::lock_guard<std::mutex> guard(mutex_);
+  if (stop_flag_.load(std::memory_order_relaxed)) {
+    return promise.set_error(Global::request_aborted_error());
+  }""".splitlines()
    expected["td/telegram/net/NetQueryDispatcher.cpp"] = dispatcher_before_pfs + old_dispatcher + dispatcher_after_pfs

    expected["td/telegram/net/NetQueryVerifier.h"] = r"""+  enum class VerificationType : int32 { PlayIntegrity, ApnsSecret };
+
-  void verify(NetQueryPtr query, string nonce);
+  void verify(NetQueryPtr query, string nonce, VerificationType verification_type);
-    enum class Type : int32 { Verification, Recaptcha };
-    Type type_ = Type::Verification;
+    enum class Type : int32 { PlayIntegrity, ApnsSecret, Recaptcha };
+    Type type_ = Type::PlayIntegrity;""".splitlines()

    expected["td/telegram/net/NetQueryVerifier.cpp"] = r"""-void NetQueryVerifier::verify(NetQueryPtr query, string nonce) {
+void NetQueryVerifier::verify(NetQueryPtr query, string nonce, VerificationType verification_type) {
-#if TD_ANDROID
-    string cloud_project_number_str;
-    std::tie(cloud_project_number_str, nonce) = split(nonce, '_');
-    TRY_RESULT_ASSIGN(cloud_project_number, to_integer_safe<int64>(cloud_project_number_str));
-    TRY_RESULT_ASSIGN(nonce, hex_decode(nonce));
-    nonce = base64url_encode(nonce);
-#endif
-    return Status::OK();
+    switch (verification_type) {
+      case VerificationType::PlayIntegrity: {
+        string cloud_project_number_str;
+        std::tie(cloud_project_number_str, nonce) = split(nonce, '_');
+        TRY_RESULT_ASSIGN(cloud_project_number, to_integer_safe<int64>(cloud_project_number_str));
+        if (cloud_project_number <= 0 || nonce.empty()) {
+          return Status::Error(400, "Invalid Play Integrity verification parameters");
+        }
+        TRY_RESULT_ASSIGN(nonce, hex_decode(nonce));
+        nonce = base64url_encode(nonce);
+        return Status::OK();
+      }
+      case VerificationType::ApnsSecret:
+        if (nonce.empty()) {
+          return Status::Error(400, "Empty APNS verification nonce");
+        }
+        return Status::OK();
+      default:
+        return Status::Error(400, "Unknown verification type");
+    }
-  verification_query.type_ = Query::Type::Verification;
+  verification_query.type_ =
+      verification_type == VerificationType::PlayIntegrity ? Query::Type::PlayIntegrity : Query::Type::ApnsSecret;
-  if (!check_utf8(action) || !check_utf8(recaptcha_key_id)) {
+  if (trim(Slice(action)).empty() || trim(Slice(recaptcha_key_id)).empty() || !check_utf8(action) ||
+      !check_utf8(recaptcha_key_id)) {
+  if (!token.empty() && trim(Slice(token)).empty()) {
+    return promise.set_error(400, "Invalid verification token");
+  }
-  } else if (verification_query.type_ == Query::Type::Verification) {
-#if TD_ANDROID
+  } else if (verification_query.type_ == Query::Type::PlayIntegrity) {
-#else
+    auto storer = DefaultStorer<telegram_api::Function>(prefix);
+    string prefix_str(storer.size(), '\0');
+    auto real_size = storer.store(MutableSlice(prefix_str).ubegin());
+    CHECK(real_size == prefix_str.size());
+    query->add_verification_prefix(prefix_str);
+    query->resend();
+  } else if (verification_query.type_ == Query::Type::ApnsSecret) {
-#endif""".splitlines()

    expected["td/telegram/DeviceTokenManager.h"] = r"""+  static constexpr int64 REREGISTER_INTERVAL = 86400;
+  static constexpr int32 MAX_REREGISTER_RETRIES = 3;
+
+  static string get_sync_time_database_key(int32 token_type);
+  static bool should_reregister_on_startup(int64 sync_time, int64 now);
+  static bool is_invalid_token_error(const Status &error);
+  static bool is_permanent_register_error(const Status &error);
+
+    int64 sync_time = 0;
+    int32 reregister_retry_count = 0;""".splitlines()

    expected["td/telegram/DeviceTokenManager.cpp"] = r"""+#include "td/utils/port/Clocks.h"
+    info.sync_time = 0;
+    info.reregister_retry_count = 0;
-    if ((info.state == TokenInfo::State::Reregister || info.state == TokenInfo::State::Sync) && info.token == token &&
-        info.other_user_ids == input_user_ids && info.is_app_sandbox == is_app_sandbox && encrypt == info.encrypt) {
-      int64 push_token_id = encrypt ? info.encryption_key_id : G()->get_option_integer("my_id");
-      return promise.set_value(td_api::make_object<td_api::pushReceiverId>(push_token_id));
+    auto now = static_cast<int64>(Clocks::system());
+    if (info.token == token && info.other_user_ids == input_user_ids && info.is_app_sandbox == is_app_sandbox &&
+        encrypt == info.encrypt) {
+      if (info.state == TokenInfo::State::Reregister ||
+          (info.state == TokenInfo::State::Sync && !should_reregister_on_startup(info.sync_time, now))) {
+        int64 push_token_id = encrypt ? info.encryption_key_id : G()->get_option_integer("my_id");
+        return promise.set_value(td_api::make_object<td_api::pushReceiverId>(push_token_id));
+      }
+      if (info.state == TokenInfo::State::Sync) {
+        info.state = TokenInfo::State::Reregister;
+        info.net_query_id = 0;
+        info.reregister_retry_count = 0;
+        info.promise.set_value(td_api::make_object<td_api::pushReceiverId>());
+        info.promise = std::move(promise);
+        loop();
+        return;
+      }
+    info.sync_time = 0;
+    info.reregister_retry_count = 0;
+      token.reregister_retry_count = 0;
+string DeviceTokenManager::get_sync_time_database_key(int32 token_type) {
+  return PSTRING() << "device_token_sync_time" << token_type;
+}
+
+bool DeviceTokenManager::should_reregister_on_startup(int64 sync_time, int64 now) {
+  if (sync_time <= 0) {
+    return true;
+  }
+  if (now < sync_time) {
+    return false;
+  }
+  return now - sync_time >= REREGISTER_INTERVAL;
+}
+
+bool DeviceTokenManager::is_invalid_token_error(const Status &error) {
+  return error.code() == 400 && begins_with(error.message(), "TOKEN_");
+}
+
+bool DeviceTokenManager::is_permanent_register_error(const Status &error) {
+  if (error.code() == 400 || error.code() == 401 || error.code() == 403 || error.code() == 406) {
+    return true;
+  }
+  return begins_with(error.message(), "FROZEN_");
+}
+
+  auto now = static_cast<int64>(Clocks::system());
+    auto sync_time_str = G()->td_db()->get_binlog_pmc()->get(get_sync_time_database_key(token_type));
+    if (!sync_time_str.empty()) {
+      token.sync_time = to_integer<int64>(sync_time_str);
+    }
-    if (token.state == TokenInfo::State::Sync && !token.token.empty()) {
+    if (token.state == TokenInfo::State::Sync && !token.token.empty() &&
+        should_reregister_on_startup(token.sync_time, now)) {
+      token.reregister_retry_count = 0;
+    G()->td_db()->get_binlog_pmc()->erase(get_sync_time_database_key(token_type));
+    if (tokens_[token_type].sync_time > 0) {
+      G()->td_db()->get_binlog_pmc()->set(get_sync_time_database_key(token_type),
+                                          to_string(tokens_[token_type].sync_time));
+    } else {
+      G()->td_db()->get_binlog_pmc()->erase(get_sync_time_database_key(token_type));
+    }
-      if (info.state == TokenInfo::State::Register) {
+      if (info.state == TokenInfo::State::Register || info.state == TokenInfo::State::Reregister) {
+      info.sync_time = 0;
+    } else {
+      info.sync_time = static_cast<int64>(Clocks::system());
+    info.reregister_retry_count = 0;
+    bool is_invalid_token = false;
+    bool is_permanent_error = false;
+      is_invalid_token = is_invalid_token_error(error);
+      is_permanent_error = is_permanent_register_error(error);
+      is_invalid_token = true;
+      is_permanent_error = true;
-      // keep trying to reregister the token
-      return set_timeout_in(clamp(retry_after, 1, 3600));
+      if (is_invalid_token) {
+        LOG(WARNING) << "Dropping rejected device token " << token_type << " without unregister";
+        info.state = TokenInfo::State::Sync;
+        info.token.clear();
+        info.sync_time = 0;
+        info.reregister_retry_count = 0;
+      } else if (is_permanent_error) {
+        LOG(WARNING) << "Stopping device token " << token_type << " reregister after permanent error";
+        info.state = TokenInfo::State::Sync;
+        info.reregister_retry_count = 0;
+        return;
+      } else if (++info.reregister_retry_count > MAX_REREGISTER_RETRIES) {
+        LOG(WARNING) << "Stopping device token " << token_type << " reregister after retry limit";
+        info.state = TokenInfo::State::Sync;
+        info.reregister_retry_count = 0;
+        return;
+      } else {
+        int32 backoff = 60 << (info.reregister_retry_count - 1);
+        return set_timeout_in(clamp(max(retry_after, backoff), 60, 3600));
+      }
-      info.state = TokenInfo::State::Unregister;
+      info.state = TokenInfo::State::Sync;
+      info.token.clear();
+      info.sync_time = 0;
+      info.reregister_retry_count = 0;
+      info.sync_time = 0;
+      info.reregister_retry_count = 0;""".splitlines()

    actual = delta(UPSTREAM, P5)
    failures = []
    for path in sorted(expected.keys() | actual.keys()):
        if expected.get(path) != actual.get(path):
            failures.append(path)
    if failures:
        raise SystemExit("p5 补丁差异发生变化，请逐项复核：\n" + "\n".join(failures))
    print(f"PASS: p5 的 {len(expected)} 个生产文件的自有补丁增删行与已审查预期一致（含限流迁移、TGDirector 优化及多平台可控生命周期）。")
    print("PASS: p5 的 MessagesManager 与上游一致，未复活已删除的 Archive 重算。")
    check_layer237()
    print("PASS: layer 237 的 td/ 完整源码树和 C 导出表（含 5 个新增导出）均与审阅结果一致。")


if __name__ == "__main__":
    main()
