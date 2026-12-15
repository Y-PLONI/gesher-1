// Copyright (C) 2026 The Gesher Authors; SPDX-License-Identifier: Apache-2.0
#pragma once

// The crash notice's fixed grammar shared by gesher-launch (compat/shell) and
// the protected authority (compat/usb_storage), which starts the desktop notice
// for an installed app itself (docs/app-crash-notices.md). Portable C++17: no
// Windows headers, so the host tests run it on every platform.

#include <cstddef>
#include <string>
#include <string_view>

// An Android application package name (PackageParser's validateName with a
// required separator): two or more segments [A-Za-z][A-Za-z0-9_]*, '.'-separated,
// at most 255 characters. It goes into a command line, so nothing else is accepted.
inline bool GesherAndroidPackageName(std::wstring_view name) {
  if (name.empty() || name.size() > 255) return false;
  bool segment_start = true, separator = false;
  for (const wchar_t c : name) {
    const bool letter = (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z');
    if (c == L'.') {
      if (segment_start) return false;
      segment_start = true;
      separator = true;
    } else if (segment_start) {
      if (!letter) return false;
      segment_start = false;
    } else if (!letter && !(c >= L'0' && c <= L'9') && c != L'_') {
      return false;
    }
  }
  return separator && !segment_start;
}

// The kind of the notice the protected authority starts after the exact
// registered app process it admitted ended (exit 1) following an unhandled
// WebView2 browser/renderer exit: `gesher-launch --app-crash PACKAGE
// webview-restart`. No report path, event, process id or other text of the
// app's: the authority derives the package from its own process record.
inline constexpr wchar_t kGesherWebViewRestartKind[] = L"webview-restart";

// The helper's complete argument string for `package`, or empty when the
// package is outside the grammar (then no notice is started).
inline std::wstring GesherWebViewRestartArguments(std::wstring_view package) {
  if (!GesherAndroidPackageName(package)) return std::wstring();
  std::wstring arguments = L"--app-crash ";
  arguments.append(package.data(), package.size());
  arguments += L" ";
  arguments += kGesherWebViewRestartKind;
  return arguments;
}
