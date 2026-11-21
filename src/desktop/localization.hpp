#pragma once

#include <plainroot/i18n/i18n.h>

namespace plainroot::plugins::desktop {
inline constexpr char domain[] = "plainroot-plugins";

inline const char* tr(const char* message) {
  const auto* translated = plainroot_i18n_gettext_v1(domain, message);
  return translated ? translated : message;
}
}
