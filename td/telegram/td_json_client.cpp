//
// Copyright Aliaksei Levin (levlam@telegram.org), Arseny Smirnov (arseny30@gmail.com) 2014-2026
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
#include "td/telegram/td_json_client.h"

#include "td/telegram/Client.h"
#include "td/telegram/ClientJson.h"

#include "td/utils/Slice.h"

#include <cstring>

void *td_json_client_create() {
  return new td::ClientJson();
}

void td_json_client_destroy(void *client) {
  delete static_cast<td::ClientJson *>(client);
}

void td_json_client_send(void *client, const char *request) {
  static_cast<td::ClientJson *>(client)->send(td::Slice(request == nullptr ? "" : request));
}

const char *td_json_client_receive(void *client, double timeout) {
  return static_cast<td::ClientJson *>(client)->receive(timeout);
}

const char *td_json_client_execute(void *client, const char *request) {
  return td::ClientJson::execute(td::Slice(request == nullptr ? "" : request));
}

int td_create_client_id() {
  return td::json_create_client_id();
}

int td_create_client_id_with_platform(int platform) {
  switch (platform) {
    case TD_LOGIN_PLATFORM_NATIVE:
      return td::json_create_client_id_with_platform(td::ClientManager::LoginPlatform::Native);
    case TD_LOGIN_PLATFORM_ANDROID:
      return td::json_create_client_id_with_platform(td::ClientManager::LoginPlatform::Android);
    case TD_LOGIN_PLATFORM_IOS:
      return td::json_create_client_id_with_platform(td::ClientManager::LoginPlatform::Ios);
    default:
      return 0;
  }
}

void td_send(int client_id, const char *request) {
  td::json_send(client_id, td::Slice(request == nullptr ? "" : request));
}

const char *td_receive(double timeout) {
  return td::json_receive(timeout);
}

const char *td_execute(const char *request) {
  return td::json_execute(td::Slice(request == nullptr ? "" : request));
}

void td_set_log_message_callback(int max_verbosity_level, td_log_message_callback_ptr callback) {
  td::ClientManager::set_log_message_callback(max_verbosity_level, callback);
}

static void zero_snapshot_auth_key(std::array<std::uint8_t, 256> &auth_key) {
  volatile std::uint8_t *p = auth_key.data();
  for (std::size_t i = 0; i < auth_key.size(); i++) {
    p[i] = 0;
  }
}

int td_get_main_session_snapshot(int client_id, td_main_session_snapshot *out) {
  if (out == nullptr) {
    return TD_MAIN_SESSION_SNAPSHOT_UNAVAILABLE;
  }
  std::memset(out, 0, sizeof(*out));
  td::ClientManager::MainSessionSnapshot snapshot;
  int code = td::ClientManager::get_manager_singleton()->get_main_session_snapshot(client_id, snapshot);
  if (code != 0) {
    zero_snapshot_auth_key(snapshot.auth_key);
    return code;
  }
  out->main_dc_id = snapshot.main_dc_id;
  out->is_test_dc = snapshot.is_test_dc ? 1 : 0;
  out->my_id = snapshot.my_id;
  std::memcpy(out->auth_key, snapshot.auth_key.data(), sizeof(out->auth_key));
  zero_snapshot_auth_key(snapshot.auth_key);
  return TD_MAIN_SESSION_SNAPSHOT_OK;
}

int64_t td_start_main_session_snapshot(int client_id) {
  return td::ClientManager::get_manager_singleton()->start_main_session_snapshot(client_id);
}

int td_wait_main_session_snapshot(int64_t request_id, int32_t timeout_ms, td_main_session_snapshot *out) {
  if (out == nullptr) {
    td::ClientManager::get_manager_singleton()->discard_main_session_snapshot(request_id);
    return TD_MAIN_SESSION_SNAPSHOT_UNAVAILABLE;
  }
  std::memset(out, 0, sizeof(*out));
  td::ClientManager::MainSessionSnapshot snapshot;
  int code = td::ClientManager::get_manager_singleton()->wait_main_session_snapshot(request_id, timeout_ms, snapshot);
  if (code != 0) {
    zero_snapshot_auth_key(snapshot.auth_key);
    return code;
  }
  out->main_dc_id = snapshot.main_dc_id;
  out->is_test_dc = snapshot.is_test_dc ? 1 : 0;
  out->my_id = snapshot.my_id;
  std::memcpy(out->auth_key, snapshot.auth_key.data(), sizeof(out->auth_key));
  zero_snapshot_auth_key(snapshot.auth_key);
  return TD_MAIN_SESSION_SNAPSHOT_OK;
}

void td_cancel_main_session_snapshot(int64_t request_id) {
  td::ClientManager::get_manager_singleton()->cancel_main_session_snapshot(request_id);
}
