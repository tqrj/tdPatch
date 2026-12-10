#pragma once

#include "td/utils/common.h"
#include "td/utils/Slice.h"

namespace td {

enum class LoginPlatform : int32 { Native = 0, Android = 1, Ios = 2 };

inline bool is_valid_login_platform(int32 value) {
  return value == static_cast<int32>(LoginPlatform::Native) || value == static_cast<int32>(LoginPlatform::Android) ||
         value == static_cast<int32>(LoginPlatform::Ios);
}

inline Slice login_platform_to_string(LoginPlatform platform) {
  switch (platform) {
    case LoginPlatform::Android:
      return Slice("android");
    case LoginPlatform::Ios:
      return Slice("ios");
    case LoginPlatform::Native:
    default:
      return Slice("native");
  }
}

}  // namespace td
