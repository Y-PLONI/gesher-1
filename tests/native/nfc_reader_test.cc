// Copyright (C) 2026 The Gesher Authors
// SPDX-License-Identifier: Apache-2.0
//
// Host contracts of the NFC reader-mode logic (compat/devices/nfc/nfc_reader.h,
// docs/decisions/0099-nfc-reader-mode-over-pcsc.md) over a PC/SC backend that
// exists only in this test executable. The ATRs, UIDs and APDUs below are
// synthetic values built from the PC/SC Part 3 and ISO/IEC 7816-4 formats; none
// comes from a real card. The production backend (pcsc_win.cc) is exercised by
// nfc_reader_probe, never by this test.

#include "nfc/nfc_reader.h"

#include <stdio.h>

#include <chrono>
#include <map>
#include <string>
#include <thread>
#include <vector>

using namespace gesher::devices::nfc;

namespace {

int g_checks = 0;
int g_failures = 0;

void Check(bool ok, const char* what) {
  ++g_checks;
  if (!ok) {
    ++g_failures;
    fprintf(stderr, "FAIL: %s\n", what);
  }
}

using Bytes = std::vector<uint8_t>;

// 3B 8n 80 01 <historical> TCK with a correct TCK.
Bytes ContactlessAtr(const Bytes& historical) {
  Bytes atr = {0x3B, static_cast<uint8_t>(0x80 | historical.size()), 0x80, 0x01};
  atr.insert(atr.end(), historical.begin(), historical.end());
  uint8_t tck = 0;
  for (size_t i = 1; i < atr.size(); ++i) tck ^= atr[i];
  atr.push_back(tck);
  return atr;
}

const Bytes kIsoDepHistorical = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x01};
const Bytes kStorageHistorical = {0x80, 0x4F, 0x0C, 0xA0, 0x00, 0x00, 0x03, 0x06,
                                  0x03, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00};
const Bytes kContactAtr = {0x3B, 0x65, 0x00, 0x00, 0x20, 0x63, 0xCB, 0xA0, 0x00};
const Bytes kUid = {0x01, 0x02, 0x03, 0x04};

struct FakeCard {
  Bytes atr;
  Bytes uid_answer;  // the reader's answer to GET DATA, SW included
  int sharing_violations = 0;
  int32_t connect_error = kScardSuccess;
};

struct FakeReader {
  std::string name;
  bool present = false;
  FakeCard card;
  uint32_t generation = 1;  // changes whenever the card is inserted or removed
};

struct Connection {
  std::string reader;
  uint32_t generation = 0;
};

class FakeBackend final : public Backend {
 public:
  std::vector<FakeReader> readers;
  std::map<CardHandle, Connection> connections;
  std::vector<std::pair<std::string, Bytes>> transmitted;  // reader, command
  std::vector<std::string> connects;
  std::vector<std::pair<CardHandle, bool>> disconnects;  // handle, reset
  std::map<std::string, Bytes> answers;  // command hex prefix -> response
  bool cancelled = false;
  int list_calls = 0;
  CardHandle next = 100;

  FakeReader* Find(const std::string& name) {
    for (auto& reader : readers) if (reader.name == name) return &reader;
    return nullptr;
  }

  void Insert(const std::string& name, FakeCard card) {
    FakeReader* reader = Find(name);
    reader->card = card;
    reader->present = true;
    ++reader->generation;
  }

  void Remove(const std::string& name) {
    FakeReader* reader = Find(name);
    reader->present = false;
    ++reader->generation;
  }

  int32_t ListReaders(std::vector<std::string>* out) override {
    ++list_calls;
    out->clear();
    for (const auto& reader : readers) out->push_back(reader.name);
    return out->empty() ? kScardNoReadersAvailable : kScardSuccess;
  }

  uint32_t Actual(const std::string& name) {
    if (name == kPnpNotification) return static_cast<uint32_t>(readers.size()) << 16;
    FakeReader* reader = Find(name);
    if (reader == nullptr) return kStateUnknown;
    return (reader->generation << 16) | (reader->present ? kStatePresent : kStateEmpty);
  }

  int32_t WaitForChange(std::vector<ReaderState>* states, uint32_t timeout_ms) override {
    if (cancelled) return kScardCancelled;
    for (const auto& state : *states) {
      if (state.reader != kPnpNotification && Find(state.reader) == nullptr) return kScardUnknownReader;
    }
    bool changed = false;
    for (auto& state : *states) {
      const uint32_t actual = Actual(state.reader);
      if ((state.current & ~kStateChanged) != actual) {
        state.event = actual | kStateChanged;
        changed = true;
      } else {
        state.event = actual;
      }
    }
    if (changed) return kScardSuccess;
    std::this_thread::sleep_for(std::chrono::milliseconds(timeout_ms < 5 ? timeout_ms : 5));
    return kScardTimeout;
  }

  void Cancel() override { cancelled = true; }

  int32_t Connect(const std::string& name, CardHandle* card, Bytes* atr) override {
    connects.push_back(name);
    FakeReader* reader = Find(name);
    if (reader == nullptr) return kScardReaderUnavailable;
    if (!reader->present) return kScardNoSmartcard;
    if (reader->card.sharing_violations > 0) {
      --reader->card.sharing_violations;
      return kScardSharingViolation;
    }
    if (reader->card.connect_error != kScardSuccess) return reader->card.connect_error;
    *card = next++;
    connections[*card] = Connection{name, reader->generation};
    *atr = reader->card.atr;
    return kScardSuccess;
  }

  int32_t Transmit(CardHandle card, const Bytes& command, Bytes* response) override {
    response->clear();
    auto connection = connections.find(card);
    if (connection == connections.end()) return kScardInvalidParameter;
    FakeReader* reader = Find(connection->second.reader);
    transmitted.emplace_back(connection->second.reader, command);
    if (reader == nullptr || !reader->present || reader->generation != connection->second.generation) {
      return kScardRemovedCard;
    }
    if (command == Bytes(std::begin(kGetUid), std::end(kGetUid))) {
      *response = reader->card.uid_answer;
      return kScardSuccess;
    }
    // Echo the command back followed by 90 00, so forwarding is observable.
    *response = command;
    response->push_back(0x90);
    response->push_back(0x00);
    return kScardSuccess;
  }

  int32_t Status(CardHandle card) override {
    auto connection = connections.find(card);
    if (connection == connections.end()) return kScardInvalidParameter;
    FakeReader* reader = Find(connection->second.reader);
    return reader != nullptr && reader->present &&
                   reader->generation == connection->second.generation
               ? kScardSuccess
               : kScardRemovedCard;
  }

  void Disconnect(CardHandle card, bool reset) override {
    disconnects.emplace_back(card, reset);
    connections.erase(card);
  }

  size_t TransmittedTo(const std::string& reader) const {
    size_t count = 0;
    for (const auto& entry : transmitted) count += entry.first == reader;
    return count;
  }
};

FakeReader Reader(const char* name) {
  FakeReader reader;
  reader.name = name;
  return reader;
}

FakeCard Card(const Bytes& atr) {
  FakeCard card;
  card.atr = atr;
  return card;
}

FakeCard IsoDepCard() {
  FakeCard card;
  card.atr = ContactlessAtr(kIsoDepHistorical);
  card.uid_answer = kUid;
  card.uid_answer.push_back(0x90);
  card.uid_answer.push_back(0x00);
  return card;
}

const char kContactless[] = "Example Corp Contactless SmartCard 0";
const char kContacted[] = "Example Corp Contacted SmartCard 0";

void ReaderNames() {
  Check(IsContactlessReaderName("Broadcom Corp Contactless SmartCard 0"), "contactless word");
  Check(!IsContactlessReaderName("Broadcom Corp Contacted SmartCard 0"), "contacted slot");
  Check(IsContactlessReaderName("ACS ACR1252 1S CL Reader PICC 0"), "PICC interface");
  Check(!IsContactlessReaderName("ACS ACR1252 1S CL Reader SAM 0"), "SAM slot of a CL reader");
  Check(IsContactlessReaderName("Identiv uTrust 3700 F CL Reader 0"), "CL word");
  Check(IsContactlessReaderName("Example NFC Reader 0"), "NFC word");
  Check(!IsContactlessReaderName("Generic Smart Card Reader Interface 0"), "generic reader");
  Check(!IsContactlessReaderName("Example Contact Reader 0"), "contact word");
  Check(!IsContactlessReaderName("ACS ACR122 0"), "unnamed contactless reader is not claimed");
  Check(!IsContactlessReaderName("ClearCard Reader 0"), "CL must be a whole word");
  Check(!IsContactlessReaderName(""), "empty name");
}

void Atrs() {
  AtrInfo iso = ParseAtr(ContactlessAtr(kIsoDepHistorical));
  Check(iso.type == CardType::kIso14443_4, "ISO-DEP ATR");
  Check(iso.historical == kIsoDepHistorical, "ISO-DEP historical bytes");
  AtrInfo empty = ParseAtr(ContactlessAtr({}));
  Check(empty.type == CardType::kIso14443_4 && empty.historical.empty(), "no historical bytes");
  AtrInfo storage = ParseAtr(ContactlessAtr(kStorageHistorical));
  Check(storage.type == CardType::kStorage, "storage ATR");
  Check(storage.standard == 0x03 && storage.name == 0x0001, "storage SS and NN");
  Bytes bad = ContactlessAtr(kIsoDepHistorical);
  bad.back() ^= 0x01;
  Check(ParseAtr(bad).type == CardType::kNotContactless, "bad TCK");
  Bytes short_atr = ContactlessAtr(kIsoDepHistorical);
  short_atr.erase(short_atr.end() - 2);
  Check(ParseAtr(short_atr).type == CardType::kNotContactless, "length mismatch");
  Check(ParseAtr(kContactAtr).type == CardType::kNotContactless, "contact ATR");
  Check(ParseAtr({}).type == CardType::kNotContactless, "empty ATR");
}

void NoReaders() {
  FakeBackend fake;
  TagReader reader(fake);
  std::vector<std::string> list;
  Check(reader.ContactlessReaders(&list) == kScardSuccess && list.empty(), "no readers: none");
  Tag tag;
  Check(reader.NextTag(20, &tag) == kScardNoReadersAvailable, "no readers: no tag");
  Check(fake.connects.empty(), "no readers: no connect");
}

void ContactSlotIsNotNfc() {
  FakeBackend fake;
  fake.readers.push_back(Reader(kContacted));
  FakeCard card = IsoDepCard();  // even a contactless-looking ATR in a contact slot
  fake.Insert(kContacted, card);
  TagReader reader(fake);
  std::vector<std::string> list;
  Check(reader.ContactlessReaders(&list) == kScardSuccess && list.empty(),
        "contact slot: no contactless reader");
  Tag tag;
  Check(reader.NextTag(30, &tag) == kScardNoReadersAvailable, "contact slot: no tag");
  Check(fake.connects.empty() && fake.transmitted.empty(), "contact slot: never connected");
}

void DiscoveryAndTransceive() {
  FakeBackend fake;
  fake.readers.push_back(Reader(kContacted));
  fake.readers.push_back(Reader(kContactless));
  fake.Insert(kContacted, Card(kContactAtr));
  fake.Insert(kContactless, IsoDepCard());
  TagReader reader(fake);
  std::vector<std::string> list;
  Check(reader.ContactlessReaders(&list) == kScardSuccess && list.size() == 1 &&
            list[0] == kContactless,
        "only the contactless reader is listed");
  Check(fake.connects.empty(), "listing readers connects to nothing");

  Tag tag;
  Check(reader.NextTag(200, &tag) == kScardSuccess, "tag discovered");
  Check(tag.serial == 1 && tag.reader == kContactless, "tag reader");
  Check(tag.id == kUid, "tag id from GET DATA");
  Check(tag.atr.type == CardType::kIso14443_4 && tag.atr.historical == kIsoDepHistorical,
        "tag ATR");
  Check(fake.connects.size() == 1 && fake.connects[0] == kContactless,
        "only the contactless reader was connected");
  Check(fake.transmitted.size() == 1 &&
            fake.transmitted[0].second == Bytes(std::begin(kGetUid), std::end(kGetUid)),
        "discovery sends only GET DATA UID");

  const Bytes select = {0x00, 0xA4, 0x04, 0x00, 0x05, 0xA0, 0x00, 0x00, 0x00, 0x01, 0x00};
  Bytes response;
  Check(reader.Transceive(tag, select, &response) == kScardSuccess, "transceive");
  Bytes expected = select;
  expected.push_back(0x90);
  expected.push_back(0x00);
  Check(response == expected, "command and answer pass unchanged");
  Check(fake.transmitted.back().second == select, "the application's command reached the card");

  const size_t sent = fake.transmitted.size();
  Check(reader.Transceive(tag, {0xFF, 0x00, 0x00, 0x00, 0x02, 0xD4, 0x02}, &response) ==
            kScardInvalidParameter,
        "reader-class APDU refused");
  Check(reader.Transceive(tag, {}, &response) == kScardInvalidParameter, "empty APDU refused");
  Check(reader.Transceive(tag, Bytes(kMaxTransceiveLength + 1, 0x00), &response) ==
            kScardInvalidParameter,
        "oversized APDU refused");
  Check(reader.Transceive(tag, Bytes(kMaxTransceiveLength, 0x00), &response) == kScardSuccess,
        "maximum APDU accepted");
  Check(fake.transmitted.size() == sent + 1, "refused APDUs never reach the reader");
  Check(reader.Present(tag) == kScardSuccess, "tag present");

  const CardHandle card = tag.card;
  reader.Release(&tag);
  Check(tag.card == 0 && tag.serial == 0, "release clears the tag");
  Check(!fake.disconnects.empty() && fake.disconnects.back() == std::make_pair(card, true),
        "release resets the card");
  Check(reader.Transceive(tag, select, &response) == kScardInvalidParameter,
        "released tag refuses transceive");

  Tag again;
  Check(reader.NextTag(30, &again) == kScardTimeout, "same card is not delivered twice");
  fake.Remove(kContactless);
  Check(reader.NextTag(30, &again) == kScardTimeout, "removed card: nothing to deliver");
  fake.Insert(kContactless, IsoDepCard());
  Check(reader.NextTag(200, &again) == kScardSuccess && again.serial == 2,
        "re-presented card is a new tag");
  fake.Remove(kContactless);
  Check(reader.Transceive(again, select, &response) == kScardRemovedCard, "lost tag");
  Check(reader.Present(again) == kScardRemovedCard, "lost tag not present");
  reader.Release(&again);
  Check(fake.TransmittedTo(kContacted) == 0, "nothing ever sent to the contact slot");
}

void NonIsoDepCards() {
  FakeBackend fake;
  fake.readers.push_back(Reader(kContactless));
  fake.Insert(kContactless, Card(ContactlessAtr(kStorageHistorical)));
  TagReader reader(fake);
  Tag tag;
  Check(reader.NextTag(40, &tag) == kScardTimeout, "storage card is not an IsoDep tag");
  Check(fake.connects.size() == 1, "storage card connected once");
  Check(fake.transmitted.empty(), "nothing sent to a storage card");
  Check(fake.disconnects.size() == 1 && !fake.disconnects[0].second,
        "storage card left as it was");

  fake.Insert(kContactless, Card(kContactAtr));
  Check(reader.NextTag(40, &tag) == kScardTimeout, "contact ATR in a contactless reader");
  Check(fake.transmitted.empty(), "nothing sent to a contact-ATR card");

  FakeCard mute = IsoDepCard();
  mute.connect_error = kScardUnresponsiveCard;
  fake.Insert(kContactless, mute);
  const size_t connects = fake.connects.size();
  Check(reader.NextTag(40, &tag) == kScardTimeout, "unresponsive card is not a tag");
  Check(fake.connects.size() == connects + 1, "unresponsive card powered once");
}

void UidUnavailableAndRetry() {
  FakeBackend fake;
  fake.readers.push_back(Reader(kContactless));
  FakeCard card = IsoDepCard();
  card.uid_answer = {0x6A, 0x81};
  card.sharing_violations = 2;
  fake.Insert(kContactless, card);
  TagReader reader(fake);
  Tag tag;
  Check(reader.NextTag(1000, &tag) == kScardSuccess, "tag after sharing violations");
  Check(tag.id.empty(), "no id when the reader does not answer GET DATA");
  Check(fake.connects.size() == 3, "connect retried while another process held the card");
  reader.Release(&tag);
}

void ReaderArrivalAndCancel() {
  FakeBackend fake;
  TagReader reader(fake);
  Tag tag;
  Check(reader.NextTag(20, &tag) == kScardNoReadersAvailable, "before arrival");
  fake.readers.push_back(Reader(kContactless));
  fake.Insert(kContactless, IsoDepCard());
  Check(reader.NextTag(200, &tag) == kScardSuccess, "reader arrival is noticed");
  reader.Release(&tag);
  fake.readers.clear();
  Check(reader.NextTag(30, &tag) == kScardNoReadersAvailable, "reader removal is noticed");
  fake.readers.push_back(Reader(kContactless));
  fake.Insert(kContactless, IsoDepCard());
  Check(reader.NextTag(200, &tag) == kScardSuccess && tag.serial == 2,
        "a returning reader's card is a new tag");
  reader.Release(&tag);
  reader.Cancel();
  Check(reader.NextTag(1000, &tag) == kScardCancelled, "cancel ends the wait");
}

}  // namespace

int main() {
  ReaderNames();
  Atrs();
  NoReaders();
  ContactSlotIsNotNfc();
  DiscoveryAndTransceive();
  NonIsoDepCards();
  UidUnavailableAndRetry();
  ReaderArrivalAndCancel();
  if (g_failures != 0) {
    fprintf(stderr, "nfc_reader_test: %d of %d checks failed\n", g_failures, g_checks);
    return 1;
  }
  printf("nfc_reader_test all passed: %d checks\n", g_checks);
  return 0;
}
