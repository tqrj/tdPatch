// Read-only extensions to the network telegram_api schema. No public TL classes change.
#pragma once

#include "td/telegram/telegram_api.h"
#include "td/tl/tl_object_parse.h"
#include "td/utils/SliceBuilder.h"
#include "td/utils/format.h"
#include "td/utils/tl_parsers.h"

#include <algorithm>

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

// Only a reply row can omit an unsupported button. The standalone RPC result
// still requires a real KeyboardButton, and never gets an empty success.
bool is_legacy_inline_action(int32 id);

struct ReplyButtons {
  struct Element {
    static object_ptr<keyboardButton> parse(TlBufferParser &p) {
      auto id = p.fetch_int();
      if (id == keyboardButton::ID) {
        return keyboardButton::fetch(p);
      }
      if (is_legacy_inline_action(id)) {
        // Consume and validate the entire historical layout, including nested objects.
        fetch<keyboardInlineButton>(p, id);
        return nullptr;
      }
      return fetch<keyboardButton>(p, id);
    }
  };

  static array<object_ptr<keyboardButton>> parse(TlBufferParser &p) {
    auto buttons = TlFetchVector<Element>::parse(p);
    if (p.get_error()) {
      return {};
    }
    buttons.erase(std::remove(buttons.begin(), buttons.end(), nullptr), buttons.end());
    return buttons;
  }
};

}  // namespace legacy
}  // namespace telegram_api
}  // namespace td
