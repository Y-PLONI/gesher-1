// Copyright (C) 2026 The Gesher Authors; SPDX-License-Identifier: Apache-2.0
// A closed WTS-user host. Only media bytes, policy replies and read-only volume
// state cross this boundary: no private process or token handle is inherited.
// Kind kNfc serves one app's NFC reader-mode session over the desktop user's
// PC/SC reader (docs/decisions/0099-nfc-reader-mode-over-pcsc.md), or with the
// info flag tells the private system server how many readers count as NFC; its
// last argument is the user's reader markings, which the authority read from
// the desktop resources snapshot, never anything the app chose.
#include "desktop_media_wire.h"
#include "../devices/brokered_camera.h"
#include "../devices/nfc/brokered_nfc.h"
#include "../media/audio/brokered_audio.h"
#include "../media/audio/shared_state.h"
#include <gesher/binder_bootstrap.h>
#include <cwchar>
#include <mutex>
#include <string>
int wmain(int argc, wchar_t** argv) {
  using namespace gesher::binder::desktop_media_wire;
  if (argc != 5) return ERROR_INVALID_PARAMETER;
  const auto number = [](const wchar_t* text, unsigned long* result) {
    wchar_t* end = nullptr; *result = std::wcstoul(text, &end, 10);
    return *text && end && !*end;
  };
  unsigned long kind = 0, info = 0, owner = 0;
  const unsigned long nfc = static_cast<unsigned long>(Kind::kNfc);
  if (!number(argv[1], &kind) || ((kind < 1 || kind > 3) && kind != nfc) ||
      !number(argv[2], &info) || info > 1 || !number(argv[3], &owner) ||
      std::wcslen(argv[4]) > (kind == nfc ? gesher::devices::nfc::kMaxMarkingsText : size_t{120}) ||
      // NFC: a session names the requesting process (owner), the reader count none.
      (kind == nfc && (info == 0) != (owner != 0))) return ERROR_INVALID_PARAMETER;
  HANDLE data = GetStdHandle(STD_INPUT_HANDLE), policy = GetStdHandle(STD_OUTPUT_HANDLE);
  if (GetFileType(data) != FILE_TYPE_PIPE || GetFileType(policy) != FILE_TYPE_PIPE) return ERROR_INVALID_HANDLE;
  DWORD mode = PIPE_READMODE_BYTE | PIPE_NOWAIT;
  if (!SetNamedPipeHandleState(policy, &mode, nullptr, nullptr)) return GetLastError();
  std::mutex policy_mutex;
  // The broker's answer: 1 allowed; for NFC a refusal may name its reason
  // (nfc_refusal.h); 0 on any failure.
  const auto answer = [&](Policy request) -> uint32_t {
    std::lock_guard guard(policy_mutex);
    uint32_t allowed = 0;
    const auto deadline = GetTickCount64() + 1500;
    return gesher::binder_bootstrap::Transfer(policy, &request, sizeof(request), true, deadline) &&
        gesher::binder_bootstrap::Transfer(policy, &allowed, sizeof(allowed), false, deadline) ? allowed : 0;
  };
  const auto exchange = [&](Policy request) { return answer(request) == 1; };
  const auto check = [&](Check query, gesher::capture_policy::Attribution attribution = {}) {
    Policy request; request.check = query; request.attribution = attribution; return exchange(request);
  };
  const auto live = [&] { return check(Check::kLive); };
  if (!live()) return ERROR_ACCESS_DENIED;
  if (kind == nfc) {
    namespace nfc_broker = gesher::devices::nfc;
    const int length = WideCharToMultiByte(CP_UTF8, 0, argv[4], -1, nullptr, 0, nullptr, nullptr);
    if (length <= 0) return ERROR_INVALID_PARAMETER;
    std::string markings(static_cast<size_t>(length), '\0');
    WideCharToMultiByte(CP_UTF8, 0, argv[4], -1, markings.data(), length, nullptr, nullptr);
    markings.resize(static_cast<size_t>(length) - 1);
    if (info != 0) {
      // The private system server's android.hardware.nfc: a count only.
      nfc_broker::ServeBrokeredReaderCount(data, nfc_broker::WinScardBackend(),
          nfc_broker::ParseReaderMarkings(markings));
    } else {
      // Android's NFC service polls only for the resumed activity; on Windows that
      // activity's window must also be the foreground window. This host is the
      // desktop user's, in the user's session, so it sees that window (the
      // protected system server's AppContainer may not open the app's process to
      // compare). `owner` is the process binderd authenticated for this session;
      // binderd holds a handle to it while the session lasts, so its id cannot be
      // reused by another process meanwhile, and live() is asked first.
      const DWORD app = static_cast<DWORD>(owner);
      const auto foreground = [app] {
        DWORD pid = 0;
        const HWND window = GetForegroundWindow();
        return window != nullptr && GetWindowThreadProcessId(window, &pid) != 0 && pid == app;
      };
      const auto start = [&]() -> int32_t {
        if (!foreground()) return nfc_broker::kRefusedNotForeground;
        Policy request; request.check = Check::kNfcStart;
        const auto reason = static_cast<int32_t>(answer(request));
        if (reason == 1) return nfc_broker::kScardSuccess;
        return nfc_broker::IsRefusal(reason) ? reason : nfc_broker::kAccessDenied;
      };
      nfc_broker::ServeBrokeredNfc(data, nfc_broker::WinScardBackend(),
          nfc_broker::ParseReaderMarkings(markings), nfc_broker::BrokerPolicy{live, start,
              [&] { return foreground() && check(Check::kNfcCheck); },
              [&] { return check(Check::kNfcFinish); }});
    }
  } else if (kind == 1) {
    gesher::devices::camera::ServeBrokeredCamera(data, info != 0, live,
        [&](const auto& attribution) { return check(Check::kCameraStart, attribution); },
        [&] { return check(Check::kCameraCheck); }, [&] { return check(Check::kCameraFinish); }, true);
    check(Check::kCameraFinish);
  } else if (kind == 2) {
    gesher::media::ServeBrokeredCapture(data, info != 0, live, [&] { return check(Check::kMicrophone); });
  } else {
    HANDLE controls = GetStdHandle(STD_ERROR_HANDLE);
    auto* view = static_cast<gesher::audio_state::DeviceState*>(
        MapViewOfFile(controls, FILE_MAP_READ, 0, 0, sizeof(gesher::audio_state::DeviceState)));
    if (!view) return GetLastError();
    gesher::media::UseBrokerAudioControls(view, false);
    gesher::media::SetBrokerVolumeFeedback([&](int stream, float volume, bool muted) {
      Policy request; request.check = Check::kSessionVolume;
      request.stream = stream; request.volume = volume; request.muted = muted;
      exchange(request);
    });
    const std::wstring label(argv[4]);
    gesher::media::ServeBrokeredAudio(data, std::u16string(label.begin(), label.end()), owner, live);
    gesher::media::SetBrokerVolumeFeedback({});
    UnmapViewOfFile(view);
  }
  CloseHandle(data); CloseHandle(policy);
  return 0;
}
