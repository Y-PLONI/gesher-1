// Copyright (C) 2026 The Gesher Authors
// SPDX-License-Identifier: Apache-2.0
//
// Manual probe of the production PC/SC backend (compat/devices/nfc/pcsc_win.cc)
// on a real PC, for docs/decisions/0099-nfc-reader-mode-over-pcsc.md.
//
//   nfc_reader_probe                 lists readers and whether Gesher would count
//                                    each as contactless. Connects to nothing.
//   nfc_reader_probe --tag SECONDS [--select-aid HEX]
//                                    waits for one ISO-DEP tag through the same
//                                    TagReader the runtime uses, then optionally
//                                    sends one SELECT by AID (00 A4 04 00 Lc AID 00).
//
// The tag mode is for a card its owner placed on the reader to validate
// discovery and transceive. It prints only lengths, types and status words,
// never the UID, ATR or response data, and it sends nothing but GET DATA (UID,
// answered by the reader) and the optional read-only SELECT. It accepts no
// arbitrary APDU. The card is reset when the probe releases it.

#include "nfc/nfc_reader.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <string>
#include <vector>

using namespace gesher::devices::nfc;

namespace {

int List() {
  Backend& backend = WinScardBackend();
  std::vector<std::string> readers;
  const int32_t rc = backend.ListReaders(&readers);
  printf("SCardListReaders: 0x%08x\n", static_cast<unsigned>(rc));
  if (rc != kScardSuccess && rc != kScardNoReadersAvailable) return 1;
  int contactless = 0;
  for (const std::string& reader : readers) {
    const bool cl = IsContactlessReaderName(reader);
    contactless += cl;
    printf("reader: %s -> %s\n", reader.c_str(), cl ? "contactless (NFC adapter)" : "not NFC");
  }
  printf("readers: %zu, contactless: %d, NFC adapter would be %s\n", readers.size(), contactless,
         contactless > 0 ? "present" : "absent");
  return 0;
}

bool ParseHex(const char* text, std::vector<uint8_t>* out) {
  const size_t length = strlen(text);
  if (length == 0 || length % 2 != 0 || length / 2 > 16 || length / 2 < 5) return false;
  for (size_t i = 0; i < length; i += 2) {
    char pair[3] = {text[i], text[i + 1], 0};
    char* end = nullptr;
    const unsigned long value = strtoul(pair, &end, 16);
    if (end != pair + 2) return false;
    out->push_back(static_cast<uint8_t>(value));
  }
  return true;
}

const char* TypeName(CardType type) {
  switch (type) {
    case CardType::kIso14443_4: return "ISO/IEC 14443-4 (IsoDep)";
    case CardType::kStorage: return "storage";
    default: return "not contactless";
  }
}

int ReadTag(unsigned seconds, const char* aid_hex) {
  std::vector<uint8_t> aid;
  if (aid_hex != nullptr && !ParseHex(aid_hex, &aid)) {
    fprintf(stderr, "--select-aid takes 5 to 16 bytes of hex\n");
    return 2;
  }
  TagReader reader(WinScardBackend());
  std::vector<std::string> readers;
  int32_t rc = reader.ContactlessReaders(&readers);
  if (rc != kScardSuccess || readers.empty()) {
    printf("no contactless reader (0x%08x): nothing to read\n", static_cast<unsigned>(rc));
    return 1;
  }
  printf("waiting up to %u s for a tag on %zu contactless reader(s)\n", seconds, readers.size());
  Tag tag;
  rc = reader.NextTag(seconds * 1000u, &tag);
  printf("NextTag: 0x%08x\n", static_cast<unsigned>(rc));
  if (rc != kScardSuccess) return 1;
  printf("tag: type %s, historical bytes %zu, id %zu bytes\n", TypeName(tag.atr.type),
         tag.atr.historical.size(), tag.id.size());
  if (!aid.empty()) {
    std::vector<uint8_t> select = {0x00, 0xA4, 0x04, 0x00, static_cast<uint8_t>(aid.size())};
    select.insert(select.end(), aid.begin(), aid.end());
    select.push_back(0x00);
    std::vector<uint8_t> response;
    rc = reader.Transceive(tag, select, &response);
    printf("SELECT: 0x%08x", static_cast<unsigned>(rc));
    if (rc == kScardSuccess && response.size() >= 2) {
      printf(", SW %02X%02X, %zu data bytes", response[response.size() - 2], response.back(),
             response.size() - 2);
    }
    printf("\n");
  }
  printf("present: 0x%08x\n", static_cast<unsigned>(reader.Present(tag)));
  reader.Release(&tag);
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc == 1) return List();
  if ((argc == 3 || argc == 5) && strcmp(argv[1], "--tag") == 0) {
    const unsigned seconds = static_cast<unsigned>(strtoul(argv[2], nullptr, 10));
    if (seconds == 0 || seconds > 120) return 2;
    if (argc == 5 && strcmp(argv[3], "--select-aid") != 0) return 2;
    return ReadTag(seconds, argc == 5 ? argv[4] : nullptr);
  }
  fprintf(stderr, "usage: nfc_reader_probe [--tag SECONDS [--select-aid HEX]]\n");
  return 2;
}
