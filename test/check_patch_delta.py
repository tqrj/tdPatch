#!/usr/bin/env python3
"""核对升级前后的自有补丁增删行；这是源码审计，不替代行为回归。"""

from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
OLD_UPSTREAM = "d1085f9cebc5a62379991ae1652673954f229c1f"
OLD_PATCHED = "401e262ed"
UPSTREAM = "1b9efe84d6e9a2e2f6eadeeea32b0726d2b8c25d"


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
        elif line.startswith(("+", "-")):
            changes.setdefault(path, []).append(line)
    return changes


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
    # TGDirector 专用出口和初始化预设位于旧 Td 参数补丁之前。
    # 固定已审查的增删行，不放宽旧补丁检查，也不从当前工作区动态生成期望。
    profile_td_delta = r"""+  // TGDirector doesn't consume traffic counters. Preset before manager creation, including on existing databases.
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
+  void get_main_session_snapshot(Promise<ClientManager::MainSessionSnapshot> promise);
+""".splitlines()
    expected["td/telegram/Client.h"] = r"""+#include <array>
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
+   * Synchronously reads an in-memory snapshot of the client's active main authorized session without touching td.binlog.
+   * Returns 0 on success, -1 if client_id is invalid/inactive/closed, -2 if not authorized, -3 if unsupported.
+   */
+  int get_main_session_snapshot(ClientId client_id, MainSessionSnapshot &out);
+""".splitlines()
    expected["td/telegram/Client.cpp"] = r"""+#include "td/utils/Promise.h"
+#include <condition_variable>
+  int get_main_session_snapshot(ClientId client_id, ClientManager::MainSessionSnapshot &out) {
+    return -3;
+  }
+
+  void get_main_session_snapshot(ClientManager::ClientId client_id,
+                                 Promise<ClientManager::MainSessionSnapshot> promise) {
+    auto it = tds_.find(client_id);
+    if (it == tds_.end() || it->second.empty()) {
+      return promise.set_error(Status::Error(404, "Client is closed"));
+    }
+    send_closure(it->second, &Td::get_main_session_snapshot, std::move(promise));
+  }
+
+  Result<ClientManager::MainSessionSnapshot> get_main_session_snapshot(ClientManager::ClientId client_id) {
+    struct WaitState {
+      std::mutex mutex;
+      std::condition_variable cv;
+      bool ready = false;
+      Result<ClientManager::MainSessionSnapshot> result;
+    };
+    auto state = std::make_shared<WaitState>();
+    auto promise = PromiseCreator::lambda([state](Result<ClientManager::MainSessionSnapshot> r_snapshot) {
+      {
+        std::lock_guard<std::mutex> lock(state->mutex);
+        state->result = std::move(r_snapshot);
+        state->ready = true;
+      }
+      state->cv.notify_one();
+    });
+    {
+      auto guard = concurrent_scheduler_->get_send_guard();
+      send_closure(multi_td_, &MultiTd::get_main_session_snapshot, client_id, std::move(promise));
+    }
+    std::unique_lock<std::mutex> lock(state->mutex);
+    state->cv.wait(lock, [&] { return state->ready; });
+    return std::move(state->result);
+  }
+
+  int get_main_session_snapshot(ClientId client_id, ClientManager::MainSessionSnapshot &out) {
+    if (ExitGuard::is_exited() || !MultiImpl::is_valid_client_id(client_id)) {
+      return -1;
+    }
+    std::shared_ptr<MultiImpl> impl;
+    {
+      auto lock = impls_mutex_.lock_read();
+      auto it = impls_.find(client_id);
+      if (it == impls_.end() || it->second.is_closed || it->second.impl == nullptr) {
+        return -1;
+      }
+      impl = it->second.impl;
+    }
+    auto r_snapshot = impl->get_main_session_snapshot(client_id);
+    if (r_snapshot.is_error()) {
+      return r_snapshot.error().code() == 401 ? -2 : -1;
+    }
+    out = r_snapshot.move_as_ok();
+    return 0;
+  }
+
+int ClientManager::get_main_session_snapshot(ClientId client_id, MainSessionSnapshot &out) {
+  return impl_->get_main_session_snapshot(client_id, out);
+}
+""".splitlines()
    expected["td/telegram/td_json_client.h"] = r"""+#include <stdint.h>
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
+ * Synchronously reads an in-memory snapshot of the client's active main authorized session without touching td.binlog.
+ * Returns 0 on success, -1 if client_id/out is invalid or client is inactive/closed, -2 if not authorized, -3 if unsupported.
+ */
+TDJSON_EXPORT int td_get_main_session_snapshot(int client_id, td_main_session_snapshot *out);
+""".splitlines()
    expected["td/telegram/td_json_client.cpp"] = r"""+#include <cstring>
+
+
+int td_get_main_session_snapshot(int client_id, td_main_session_snapshot *out) {
+  if (out == nullptr) {
+    return -1;
+  }
+  std::memset(out, 0, sizeof(*out));
+  td::ClientManager::MainSessionSnapshot snapshot;
+  int code = td::ClientManager::get_manager_singleton()->get_main_session_snapshot(client_id, snapshot);
+  if (code != 0) {
+    return code;
+  }
+  out->main_dc_id = snapshot.main_dc_id;
+  out->is_test_dc = snapshot.is_test_dc ? 1 : 0;
+  out->my_id = snapshot.my_id;
+  std::memcpy(out->auth_key, snapshot.auth_key.data(), sizeof(out->auth_key));
+  std::memset(snapshot.auth_key.data(), 0, snapshot.auth_key.size());
+  return 0;
+}""".splitlines()
    actual = delta(UPSTREAM)
    failures = []
    for path in sorted(expected.keys() | actual.keys()):
        if expected.get(path) != actual.get(path):
            failures.append(path)
    if failures:
        raise SystemExit("魔改补丁差异发生变化，请逐项复核：\n" + "\n".join(failures))
    print(f"PASS: {len(expected)} 个生产文件的自有补丁增删行与已审查预期一致（含限流迁移及 TGDirector 优化）。")
    print("PASS: MessagesManager 与上游一致，未复活已删除的 Archive 重算。")


if __name__ == "__main__":
    main()
