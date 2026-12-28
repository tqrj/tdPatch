#pragma once

#include "td/telegram/telegram_api.h"
#include "td/utils/misc.h"
#include "td/utils/tests.h"
#include "td/utils/tl_parsers.h"

namespace compat {

inline td::BufferSlice wire(td::Slice hex) {
  return td::BufferSlice(td::hex_decode(hex).move_as_ok());
}

// 只读取独立编排的合成结果，不发起 RPC。每个结果都必须精确读到包尾。
template <class Method>
auto read_result(const td::string &hex) {
  auto data = wire(hex);
  td::TlBufferParser p(&data);
  auto result = Method::fetch_result(p);
  p.fetch_end();
  LOG_CHECK(!p.get_error()) << p.get_error();
  ASSERT_TRUE(result != nullptr);
  return result;
}

template <class Method>
void reject_result(const td::string &hex) {
  auto data = wire(hex);
  td::TlBufferParser p(&data);
  Method::fetch_result(p);
  p.fetch_end();
  ASSERT_TRUE(p.get_error());
}

template <class Expected, class Actual>
const Expected &checked(const td::tl_object_ptr<Actual> &value) {
  ASSERT_TRUE(value != nullptr);
  const td::TlObject &object = *value;
  ASSERT_EQ(Expected::ID, object.get_id());
  return static_cast<const Expected &>(object);
}

// 普通行和内联行共用同一份会话页与后续字段，样本见 url.cpp。
void check_omitted_reply(const td::string &encoded);

}  // namespace compat
