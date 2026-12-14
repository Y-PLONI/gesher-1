// Copyright (C) 2026 The Gesher Authors
// SPDX-License-Identifier: Apache-2.0
//
// Gesher (devices track, docs/decisions/0099-nfc-reader-mode-over-pcsc.md): see
// nfc_reader.h. Nothing here sends a command to a card on its own initiative:
// discovery connects (which powers the card, as entering an NFC field does) and
// asks the reader for the UID; every other byte comes from the application.

#include "nfc_reader.h"

#include <algorithm>
#include <chrono>

namespace gesher::devices::nfc {
namespace {

// PC/SC Part 3's registered application provider identifier for storage cards.
constexpr uint8_t kPcscRid[] = {0xA0, 0x00, 0x00, 0x03, 0x06};

// While a card is present but could not be connected (another process holds it
// exclusively for a moment), look again this often instead of waiting for the
// next state change, which may never come.
constexpr uint32_t kRetryMs = 100;

// An internal result: the present card is not one Gesher delivers as a tag.
constexpr int32_t kSkipped = 1;

std::vector<std::string> Words(std::string_view name) {
  std::vector<std::string> words;
  std::string word;
  for (char c : name) {
    if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
      word.push_back(c);
    } else if (c >= 'A' && c <= 'Z') {
      word.push_back(static_cast<char>(c - 'A' + 'a'));
    } else if (!word.empty()) {
      words.push_back(word);
      word.clear();
    }
  }
  if (!word.empty()) words.push_back(word);
  return words;
}

bool Has(const std::vector<std::string>& words, std::string_view word) {
  return std::find(words.begin(), words.end(), word) != words.end();
}

uint64_t NowMs() {
  return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count());
}

}  // namespace

AtrInfo ParseAtr(const std::vector<uint8_t>& atr) {
  AtrInfo info;
  // TS=3B (direct convention), T0=8n (TD1 follows, n historical bytes),
  // TD1=80 (TD2 follows, T=0), TD2=01 (T=1), historical bytes, TCK.
  if (atr.size() < 5 || atr[0] != 0x3B || (atr[1] & 0xF0) != 0x80 || atr[2] != 0x80 ||
      atr[3] != 0x01) {
    return info;
  }
  const size_t historical = atr[1] & 0x0F;
  if (atr.size() != 4 + historical + 1) return info;
  uint8_t check = 0;
  for (size_t i = 1; i < atr.size(); ++i) check ^= atr[i];  // T0..TCK XOR to zero
  if (check != 0) return info;
  const auto begin = atr.begin() + 4;
  const auto end = begin + static_cast<std::ptrdiff_t>(historical);
  // Storage cards: 80 4F 0C <RID A0 00 00 03 06> SS NN NN 00 00 00 00.
  if (historical == 15 && begin[0] == 0x80 && begin[1] == 0x4F && begin[2] == 0x0C &&
      std::equal(std::begin(kPcscRid), std::end(kPcscRid), begin + 3)) {
    info.type = CardType::kStorage;
    info.standard = begin[8];
    info.name = static_cast<uint16_t>((begin[9] << 8) | begin[10]);
    return info;
  }
  info.type = CardType::kIso14443_4;
  info.historical.assign(begin, end);
  return info;
}

bool IsContactlessReaderName(std::string_view name) {
  const std::vector<std::string> words = Words(name);
  // A contact slot or a SAM slot of a combined reader is never NFC, whatever
  // else its name says ("... CL Reader SAM 0", "Contacted SmartCard").
  if (Has(words, "sam") || Has(words, "contacted") || Has(words, "contact")) return false;
  return Has(words, "contactless") || Has(words, "picc") || Has(words, "nfc") ||
         Has(words, "cl");
}

int32_t TagReader::ContactlessReaders(std::vector<std::string>* readers) {
  readers->clear();
  std::vector<std::string> all;
  const int32_t rc = backend_.ListReaders(&all);
  if (rc == kScardNoReadersAvailable) return kScardSuccess;
  if (rc != kScardSuccess) return rc;
  for (const std::string& reader : all) {
    if (IsContactlessReaderName(reader)) readers->push_back(reader);
  }
  return kScardSuccess;
}

int32_t TagReader::Refresh() {
  std::vector<std::string> readers;
  const int32_t rc = ContactlessReaders(&readers);
  if (rc != kScardSuccess) return rc;
  std::vector<Slot> slots;
  for (const std::string& reader : readers) {
    auto old = std::find_if(slots_.begin(), slots_.end(),
                            [&](const Slot& slot) { return slot.reader == reader; });
    if (old != slots_.end()) {
      slots.push_back(*old);
    } else {
      Slot slot;
      slot.reader = reader;
      slots.push_back(slot);
    }
  }
  slots_ = std::move(slots);
  listed_ = true;
  return kScardSuccess;
}

int32_t TagReader::TryConnect(Slot* slot, Tag* tag) {
  std::lock_guard<std::mutex> lock(mutex_);
  CardHandle card = 0;
  std::vector<uint8_t> atr;
  int32_t rc = backend_.Connect(slot->reader, &card, &atr);
  if (rc != kScardSuccess) return rc;
  AtrInfo info = ParseAtr(atr);
  if (info.type != CardType::kIso14443_4) {
    // Not an ISO-DEP contactless card (a storage card, or a contact card in a
    // reader that claims to be contactless): not delivered as a tag. Nothing
    // was sent to it; leave it as it is until it is removed.
    backend_.Disconnect(card, false);
    slot->delivered = true;
    return kSkipped;
  }
  std::vector<uint8_t> command(std::begin(kGetUid), std::end(kGetUid));
  std::vector<uint8_t> response;
  std::vector<uint8_t> id;
  rc = backend_.Transmit(card, command, &response);
  if (rc == kScardSuccess && response.size() >= 2 && response[response.size() - 2] == 0x90 &&
      response.back() == 0x00) {
    id.assign(response.begin(), response.end() - 2);
  } else if (rc == kScardRemovedCard || rc == kScardResetCard) {
    backend_.Disconnect(card, false);
    return rc;
  }
  slot->delivered = true;
  tag->serial = ++serial_;
  tag->reader = slot->reader;
  tag->card = card;
  tag->id = std::move(id);
  tag->atr = std::move(info);
  return kScardSuccess;
}

int32_t TagReader::NextTag(uint32_t timeout_ms, Tag* tag) {
  const uint64_t deadline = NowMs() + timeout_ms;
  for (;;) {
    if (!listed_) {
      const int32_t rc = Refresh();
      if (rc != kScardSuccess) return rc;
    }
    bool retry = false;
    for (Slot& slot : slots_) {
      if (!(slot.state & kStatePresent) || slot.delivered || (slot.state & kStateMute)) continue;
      const int32_t rc = TryConnect(&slot, tag);
      if (rc == kScardSuccess) return rc;
      if (rc == kScardSharingViolation) {
        retry = true;
      } else if (rc != kScardNoSmartcard && rc != kScardRemovedCard && rc != kScardResetCard) {
        // A card that would not answer (mute, wrong protocol) is not a tag;
        // do not power it up again until it leaves the field.
        slot.delivered = true;
      }
    }
    const uint64_t now = NowMs();
    if (now >= deadline) return slots_.empty() ? kScardNoReadersAvailable : kScardTimeout;
    uint32_t wait = static_cast<uint32_t>(std::min<uint64_t>(deadline - now, UINT32_MAX - 1));
    if (retry) wait = std::min(wait, kRetryMs);

    std::vector<ReaderState> states;
    states.push_back(ReaderState{kPnpNotification, pnp_state_, kStateUnaware});
    for (const Slot& slot : slots_) {
      states.push_back(ReaderState{slot.reader, slot.state, kStateUnaware});
    }
    const int32_t rc = backend_.WaitForChange(&states, wait);
    if (rc == kScardTimeout) continue;
    if (rc == kScardUnknownReader) {
      listed_ = false;  // a reader left between listing and waiting
      continue;
    }
    if (rc != kScardSuccess) {
      if (rc != kScardCancelled) listed_ = false;
      return rc;
    }
    if (states.size() != slots_.size() + 1) return kScardInvalidParameter;
    if (states[0].event & kStateChanged) {
      pnp_state_ = states[0].event & ~kStateChanged;
      listed_ = false;  // a reader arrived or left
    }
    for (size_t i = 0; i < slots_.size(); ++i) {
      const uint32_t event = states[i + 1].event;
      if (!(event & kStateChanged)) continue;
      Slot& slot = slots_[i];
      // The card left the field, or (the reader's insertion/removal count in
      // the high word moved) another card took its place between two waits.
      if (!(event & kStatePresent) || (event >> 16) != (slot.state >> 16)) slot.delivered = false;
      slot.state = event & ~kStateChanged;
      if (event & (kStateUnknown | kStateUnavailable)) listed_ = false;
    }
  }
}

int32_t TagReader::Transceive(const Tag& tag, const std::vector<uint8_t>& command,
                              std::vector<uint8_t>* response) {
  response->clear();
  if (tag.card == 0 || command.empty() || command.size() > kMaxTransceiveLength) {
    return kScardInvalidParameter;
  }
  // CLA FF is PC/SC's reader class: the reader would execute it (load keys,
  // change its configuration, send raw frames) instead of the tag. Android's
  // IsoDep addresses the tag only, so such commands are not forwarded.
  if (command[0] == 0xFF) return kScardInvalidParameter;
  std::lock_guard<std::mutex> lock(mutex_);
  return backend_.Transmit(tag.card, command, response);
}

int32_t TagReader::Present(const Tag& tag) {
  if (tag.card == 0) return kScardRemovedCard;
  std::lock_guard<std::mutex> lock(mutex_);
  return backend_.Status(tag.card);
}

void TagReader::Release(Tag* tag) {
  if (tag->card != 0) {
    std::lock_guard<std::mutex> lock(mutex_);
    backend_.Disconnect(tag->card, true);
  }
  *tag = Tag{};
}

}  // namespace gesher::devices::nfc
