// Read-only extensions to the network telegram_api schema. No public TL classes change.
#pragma once

#include "td/telegram/telegram_api.h"
#include "td/utils/SliceBuilder.h"
#include "td/utils/format.h"
#include "td/utils/tl_parsers.h"

namespace td {
namespace telegram_api {
namespace legacy {

template <class T>
object_ptr<T> unknown(TlBufferParser &p, int32 id) {
  if constexpr (std::is_final<T>::value) {
    p.set_error(PSTRING() << "Wrong constructor " << id << " found instead of " << T::ID);
  } else {
    p.set_error(PSTRING() << "Unknown constructor found " << format::as_hex(id));
  }
  return nullptr;
}

// Multi-constructor results enter here only on the default branch of T::fetch.
// Specializations are limited to the expected result, including inside vectors.
template <class T>
object_ptr<T> fetch(TlBufferParser &p, int32 id) {
  return unknown<T>(p, id);
}

#include "td/telegram/telegram_api_legacy.inc"

// A single-constructor type's own fetch() starts *after* its constructor number.
template <class T>
struct Boxed {
  static object_ptr<T> parse(TlBufferParser &p) {
    auto id = p.fetch_int();
    return id == T::ID ? T::fetch(p) : fetch<T>(p, id);
  }
};

}  // namespace legacy
}  // namespace telegram_api
}  // namespace td
