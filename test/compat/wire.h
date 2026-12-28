#pragma once

#include "td/telegram/telegram_api.h"
#include "td/utils/misc.h"
#include "td/utils/tests.h"
#include "td/utils/tl_parsers.h"

namespace compat {

inline td::BufferSlice wire(td::Slice hex) {
  return td::BufferSlice(td::hex_decode(hex).move_as_ok());
}

template <class Expected, class Actual>
const Expected &checked(const td::tl_object_ptr<Actual> &value) {
  ASSERT_TRUE(value != nullptr);
  const td::TlObject &object = *value;
  ASSERT_EQ(Expected::ID, object.get_id());
  return static_cast<const Expected &>(object);
}

}  // namespace compat
