// Copyright (C) 2026 The Gesher Authors
// SPDX-License-Identifier: Apache-2.0
//
// Gesher (devices track, docs/decisions/0099-nfc-reader-mode-over-pcsc.md): the
// reader-mode logic between Android's NfcAdapter and a PC/SC Backend (pcsc.h).
//
// What this layer reports is what the PC's contactless reader reports:
// - An NFC adapter exists only while Windows exposes at least one reader that
//   identifies itself as contactless (IsContactlessReaderName). A contact-only
//   smart-card slot is never presented as NFC.
// - A tag is delivered only for a card whose ATR is the PC/SC Part 3 ATR of a
//   contactless card (ParseAtr). A contact card is never a tag, even if a
//   reader's name claims it is contactless.
// - Transceive sends the application's command to the card unchanged and
//   returns the card's answer unchanged. Commands the PC/SC reader, not the
//   card, would execute (class byte FF) are refused rather than forwarded.
#pragma once

#include "pcsc.h"

#include <stdint.h>

#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace gesher::devices::nfc {

// IsoDep's limit without extended-length APDUs (Android's IsoDep reports 261
// unless the controller supports extended length; PC/SC gives no portable way
// to learn a contactless reader's limit, so Gesher does not claim more).
inline constexpr size_t kMaxTransceiveLength = 261;

// The PC/SC Part 3 GET DATA pseudo-APDU for the card's UID (or PUPI for
// ISO/IEC 14443 Type B). The reader answers it; the card does not see it.
inline constexpr uint8_t kGetUid[] = {0xFF, 0xCA, 0x00, 0x00, 0x00};

enum class CardType {
  kNotContactless,  // not a PC/SC Part 3 contactless ATR: a contact card, or unknown
  kIso14443_4,      // ISO/IEC 14443-4 (ISO-DEP) card: Android's IsoDep
  kStorage,         // a storage card (e.g. MIFARE Classic/Ultralight, FeliCa, ISO 15693)
};

struct AtrInfo {
  CardType type = CardType::kNotContactless;
  // ISO-DEP: the ATR's historical bytes (Type A: ATS historical bytes;
  // Type B: ATQB application data, protocol info and MBLI/CID, per PC/SC Part 3).
  std::vector<uint8_t> historical;
  // Storage cards: PC/SC Part 3's standard (SS) and card name (NN) bytes.
  uint8_t standard = 0;
  uint16_t name = 0;
};

// Parses an ATR the way PC/SC Part 3 builds it for contactless cards:
// 3B 8n 80 01 <n historical bytes> TCK, with a valid TCK.
AtrInfo ParseAtr(const std::vector<uint8_t>& atr);

// Whether a PC/SC reader name identifies a contactless (PICC/NFC) interface.
// Contactless readers name themselves so ("Contactless", "PICC", "NFC", a
// trailing "CL" word); a contact slot ("Contacted SmartCard", "SAM") does not.
// A reader that does not identify itself is not counted: Gesher does not claim
// NFC hardware it cannot confirm (see the ADR's open questions).
bool IsContactlessReaderName(std::string_view name);

struct Tag {
  uint64_t serial = 0;  // per-TagReader discovery counter; 0 = no tag
  std::string reader;
  CardHandle card = 0;
  std::vector<uint8_t> id;  // GET DATA UID; empty if the reader did not answer it
  AtrInfo atr;
};

class TagReader {
 public:
  explicit TagReader(Backend& backend) : backend_(backend) {}
  TagReader(const TagReader&) = delete;
  TagReader& operator=(const TagReader&) = delete;

  // The contactless readers Windows exposes now. Never connects to a card.
  // kScardSuccess with an empty list means readers exist but none is contactless.
  int32_t ContactlessReaders(std::vector<std::string>* readers);

  // Waits up to `timeout_ms` for an ISO-DEP card that entered a contactless
  // reader's field and has not been delivered since it arrived. On success the
  // card is connected and `tag` owns it until Release. Returns kScardTimeout
  // when no new card arrived, kScardCancelled after Cancel, and
  // kScardNoReadersAvailable when no contactless reader is present.
  int32_t NextTag(uint32_t timeout_ms, Tag* tag);

  // IsoDep.transceive: one command APDU to the tag's card, the card's whole
  // answer (data and SW1 SW2) back. kScardRemovedCard means the tag was lost.
  int32_t Transceive(const Tag& tag, const std::vector<uint8_t>& command,
                     std::vector<uint8_t>* response);

  // Whether the tag's card is still in the field (Tag presence check).
  int32_t Present(const Tag& tag);

  // Disconnects and resets the tag's card. Idempotent.
  void Release(Tag* tag);

  // Ends a NextTag blocked on another thread.
  void Cancel() { backend_.Cancel(); }

 private:
  struct Slot {
    std::string reader;
    uint32_t state = kStateUnaware;
    bool delivered = false;  // the card now present was already delivered
  };

  int32_t Refresh();
  int32_t TryConnect(Slot* slot, Tag* tag);

  Backend& backend_;
  std::mutex mutex_;  // card operations; NextTag's wait runs without it
  std::vector<Slot> slots_;
  uint32_t pnp_state_ = kStateUnaware;
  bool listed_ = false;
  uint64_t serial_ = 0;
};

}  // namespace gesher::devices::nfc
