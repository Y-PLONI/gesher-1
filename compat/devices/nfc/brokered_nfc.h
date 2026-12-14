// Copyright (C) 2026 The Gesher Authors
// SPDX-License-Identifier: Apache-2.0
//
// Gesher (devices track, docs/decisions/0099-nfc-reader-mode-over-pcsc.md, "the
// broker boundary"): reader mode for an app process in an AppContainer. The app
// process never calls PC/SC. It opens an NFC connection to binderd
// (binder_endpoint::OpenNfc); binderd authenticates the peer and relays it to
// the closed desktop-user host (desktop_media_host.cc, kind kNfc), or on a
// developer device serves it itself. The host runs a DirectSession over the
// Smart Card service as the desktop user and asks the policy (system_server,
// over the capture-policy channel: android.permission.NFC for the
// authenticated uid, the installation, the foreground) before it starts and
// every 50 ms while the session lasts; a refusal ends the session and releases
// the card (resetting it when it was held exclusively).
//
// The pipe carries only reader-mode operations: start with the technology
// flags, next tag (serial, card type, id, historical bytes), transceive
// (serial, APDU) and its answer, presence, release, stop. It never carries a
// reader name, an SCardControl code, a CLA FF APDU or a PC/SC handle; the
// readers come from the user's markings that the host was started with.
#pragma once

#include "nfc_session.h"

#include <windows.h>

#include <functional>
#include <memory>

namespace gesher::devices::nfc {

inline constexpr uint32_t kBrokerMagic = 0x3143464E;  // "NFC1"
inline constexpr uint32_t kBrokerVersion = 1;
// The longest NextTag wait one request may ask the host for: the host
// re-checks the policy between requests.
inline constexpr uint32_t kMaxPollMs = 250;

// The app side. `pipe` is a connection binderd authenticated (taken over:
// closed by the session, or here on failure). Returns null with `status` set
// when the broker refused the session (kAccessDenied) or was unreachable.
std::unique_ptr<Session> OpenBrokeredSession(HANDLE pipe, uint32_t flags, int32_t* status);

struct BrokerPolicy {
  std::function<bool()> live;        // the requesting process is still the broker's peer
  std::function<bool()> start;       // may this app start reader mode now?
  std::function<bool()> authorized;  // may it still use it? (asked every 50 ms)
  std::function<bool()> finish;      // the session ended
};

// The host side: serves one app's session on `pipe` until it stops, the pipe
// breaks or the policy refuses. `readers` is the user's markings.
void ServeBrokeredNfc(HANDLE pipe, Backend& backend, const ReaderPolicy& readers,
                      const BrokerPolicy& policy);

}  // namespace gesher::devices::nfc
