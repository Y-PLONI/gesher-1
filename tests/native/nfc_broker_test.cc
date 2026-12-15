// Copyright (C) 2026 The Gesher Authors
// SPDX-License-Identifier: Apache-2.0
//
// Host contracts of NFC reader-mode sessions and the broker wire
// (compat/devices/nfc/nfc_session.h, brokered_nfc.h;
// docs/decisions/0099-nfc-reader-mode-over-pcsc.md): the app-side session and
// ServeBrokeredNfc talk over a real Windows pipe, the host over a PC/SC backend
// that exists only in this test executable. The ATRs, UIDs and APDUs are
// synthetic; none comes from a real card. The policy callbacks stand in for
// system_server's answers (permission, foreground) that binderd relays.

#include "nfc/brokered_nfc.h"

#include <stdio.h>

#include <atomic>
#include <chrono>
#include <map>
#include <mutex>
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

const char kReader[] = "Example Corp Contacted SmartCard 0";
const Bytes kUid = {0x01, 0x02, 0x03, 0x04};
const Bytes kHistorical = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x01};

// 3B 8n 80 01 <historical> TCK: a PC/SC Part 3 ISO-DEP ATR.
Bytes IsoDepAtr() {
  Bytes atr = {0x3B, static_cast<uint8_t>(0x80 | kHistorical.size()), 0x80, 0x01};
  atr.insert(atr.end(), kHistorical.begin(), kHistorical.end());
  uint8_t tck = 0;
  for (size_t i = 1; i < atr.size(); ++i) tck ^= atr[i];
  atr.push_back(tck);
  return atr;
}

// One reader; a T=1 card that echoes each command followed by 90 00.
class FakeBackend final : public Backend {
 public:
  std::mutex mutex;
  bool present = false;
  int other_clients = 0;
  uint32_t generation = 1;
  std::map<CardHandle, uint32_t> connections;  // handle -> generation
  std::vector<Share> connects;
  std::vector<Bytes> transmitted;
  std::vector<std::pair<CardHandle, bool>> disconnects;
  CardHandle next = 100;

  void Insert() {
    std::lock_guard<std::mutex> lock(mutex);
    present = true;
    ++generation;
  }

  void Remove() {
    std::lock_guard<std::mutex> lock(mutex);
    present = false;
    ++generation;
  }

  size_t Connects() {
    std::lock_guard<std::mutex> lock(mutex);
    return connects.size();
  }

  size_t Transmitted() {
    std::lock_guard<std::mutex> lock(mutex);
    return transmitted.size();
  }

  bool Disconnected(bool* reset) {
    std::lock_guard<std::mutex> lock(mutex);
    if (disconnects.empty()) return false;
    *reset = disconnects.back().second;
    return true;
  }

  int32_t list_error = kScardSuccess;  // e.g. the Smart Card service refusing this identity

  int32_t ListReaders(std::vector<std::string>* readers) override {
    readers->clear();
    if (list_error != kScardSuccess) return list_error;
    readers->assign(1, kReader);
    return kScardSuccess;
  }

  int32_t WaitForChange(std::vector<ReaderState>* states, uint32_t timeout_ms) override {
    bool changed = false;
    {
      std::lock_guard<std::mutex> lock(mutex);
      for (auto& state : *states) {
        const uint32_t actual = state.reader == kPnpNotification
                                    ? (1u << 16)
                                    : (generation << 16) | (present ? kStatePresent : kStateEmpty) |
                                          (other_clients ? kStateInUse : 0);
        state.atr = state.reader != kPnpNotification && present ? IsoDepAtr() : Bytes();
        state.event = actual | ((state.current & ~kStateChanged) != actual ? kStateChanged : 0);
        changed |= (state.event & kStateChanged) != 0;
      }
    }
    if (changed) return kScardSuccess;
    std::this_thread::sleep_for(std::chrono::milliseconds(timeout_ms < 5 ? timeout_ms : 5));
    return kScardTimeout;
  }

  void Cancel() override {}

  int32_t Connect(const std::string&, Share share, CardHandle* card, Bytes* atr,
                  Protocol* protocol) override {
    std::lock_guard<std::mutex> lock(mutex);
    connects.push_back(share);
    if (!present) return kScardNoSmartcard;
    if (share == Share::kExclusive && other_clients) return kScardSharingViolation;
    *card = next++;
    connections[*card] = generation;
    *atr = IsoDepAtr();
    *protocol = Protocol::kT1;
    return kScardSuccess;
  }

  int32_t BeginTransaction(CardHandle) override { return kScardSuccess; }
  void EndTransaction(CardHandle) override {}

  int32_t Transmit(CardHandle card, Protocol, const Bytes& command, Bytes* response) override {
    std::lock_guard<std::mutex> lock(mutex);
    response->clear();
    auto connection = connections.find(card);
    if (connection == connections.end()) return kScardInvalidParameter;
    transmitted.push_back(command);
    if (!present || connection->second != generation) return kScardRemovedCard;
    if (command == Bytes(std::begin(kGetUid), std::end(kGetUid))) {
      *response = kUid;
    } else {
      *response = command;
    }
    response->push_back(0x90);
    response->push_back(0x00);
    return kScardSuccess;
  }

  int32_t Status(CardHandle card) override {
    std::lock_guard<std::mutex> lock(mutex);
    auto connection = connections.find(card);
    if (connection == connections.end()) return kScardInvalidParameter;
    return present && connection->second == generation ? kScardSuccess : kScardRemovedCard;
  }

  void Disconnect(CardHandle card, bool reset) override {
    std::lock_guard<std::mutex> lock(mutex);
    disconnects.emplace_back(card, reset);
    connections.erase(card);
  }
};

struct Policy {
  std::atomic<bool> live{true};
  std::atomic<bool> start{true};
  std::atomic<int32_t> refusal{kAccessDenied};  // what a refused start answers
  std::atomic<bool> authorized{true};
  std::atomic<int> starts{0};
  std::atomic<int> checks{0};
  std::atomic<int> finishes{0};

  BrokerPolicy Callbacks() {
    return BrokerPolicy{
        [this] { return live.load(); },
        [this]() -> int32_t {
          ++starts;
          return start.load() ? kScardSuccess : refusal.load();
        },
        [this] {
          ++checks;
          return authorized.load();
        },
        [this] {
          ++finishes;
          return true;
        },
    };
  }
};

// A connected pipe pair, as binderd hands the host one end and the app the other.
bool PipePair(HANDLE* host, HANDLE* app) {
  static int counter = 0;
  const std::wstring name = L"\\\\.\\pipe\\gesher-nfc-broker-test-" +
                            std::to_wstring(GetCurrentProcessId()) + L"-" +
                            std::to_wstring(++counter);
  *host = CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE | PIPE_READMODE_BYTE,
                           1, 1 << 17, 1 << 17, 0, nullptr);
  if (*host == INVALID_HANDLE_VALUE) return false;
  *app = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE | FILE_WRITE_ATTRIBUTES, 0,
                     nullptr, OPEN_EXISTING, 0, nullptr);
  if (*app == INVALID_HANDLE_VALUE) return false;
  return ConnectNamedPipe(*host, nullptr) || GetLastError() == ERROR_PIPE_CONNECTED;
}

class Host {
 public:
  Host(FakeBackend& backend, const ReaderPolicy& readers, Policy& policy, HANDLE* app) {
    HANDLE host = INVALID_HANDLE_VALUE;
    Check(PipePair(&host, app), "pipe pair");
    host_ = host;
    BrokerPolicy callbacks = policy.Callbacks();
    thread_ = std::thread([this, &backend, readers, callbacks] {
      ServeBrokeredNfc(host_, backend, readers, callbacks);
      // As binderd does once the host has returned: the app sees the pipe break.
      CloseHandle(host_);
      done_ = true;
    });
  }
  ~Host() {
    if (thread_.joinable()) thread_.join();
  }
  bool Done(int wait_ms) {
    for (int i = 0; i < wait_ms / 5 && !done_; ++i) Sleep(5);
    return done_;
  }

 private:
  HANDLE host_ = INVALID_HANDLE_VALUE;
  std::thread thread_;
  std::atomic<bool> done_{false};
};

ReaderPolicy Marked() {
  ReaderPolicy policy;
  policy.nfc.push_back(kReader);
  return policy;
}

void Markings() {
  ReaderPolicy policy = ParseReaderMarkings("\xEF\xBB\xBF+Example Corp Contacted SmartCard 0\r\n"
                                            "-Example Corp Contactless SAM 0|junk\n+\n\n");
  Check(policy.nfc.size() == 1 && policy.nfc[0] == kReader, "markings: NFC entry");
  Check(policy.not_nfc.size() == 1 && policy.not_nfc[0] == "Example Corp Contactless SAM 0",
        "markings: not-NFC entry, '|' separates");
  Check(ParseReaderMarkings("+a\x01" "b").nfc.empty(), "markings: control characters refused");
  Check(ParseReaderMarkings(std::string(kMaxMarkingsText + 1, '+')).nfc.empty(),
        "markings: an oversized setting is ignored");
  std::string many;
  for (int i = 0; i < 40; ++i) many += "+Reader " + std::to_string(i) + "\n";
  Check(ParseReaderMarkings(many).nfc.size() == kMaxMarkings, "markings: bounded count");
  Check(ClassifyReader(kReader, Marked()) == ReaderClass::kNfc &&
            ClassifyReader(kReader, ParseReaderMarkings("")) == ReaderClass::kUnknown,
        "markings: a marked contact-named reader is NFC, unmarked it is not");
}

void Refused() {
  FakeBackend fake;
  fake.Insert();
  Policy policy;
  policy.start = false;
  HANDLE app = INVALID_HANDLE_VALUE;
  {
    Host host(fake, Marked(), policy, &app);
    int32_t status = 0;
    auto session = OpenBrokeredSession(app, kFlagNfcA | kFlagNfcB, &status);
    Check(!session && status == kAccessDenied, "refused: the policy's refusal reaches the app");
    Check(host.Done(2000), "refused: the host returns");
  }
  Check(fake.Connects() == 0, "refused: no card connected without the policy");
  Check(policy.finishes == 1, "refused: the session is finished");

  // The reason reaches the app as its own code.
  Policy reasoned;
  reasoned.start = false;
  reasoned.refusal = kRefusedByPolicy;
  {
    Host host(fake, Marked(), reasoned, &app);
    int32_t status = 0;
    Check(!OpenBrokeredSession(app, kFlagNfcA, &status) && status == kRefusedByPolicy &&
              IsRefusal(status) && DescribeRefusal(status) != nullptr,
          "refused: the policy's reason code reaches the app");
  }
  Policy gone;
  gone.live = false;
  {
    Host host(fake, Marked(), gone, &app);
    int32_t status = 0;
    Check(!OpenBrokeredSession(app, kFlagNfcA, &status) && status == kRefusedNotLive &&
              gone.starts == 0,
          "refused: a process that is not live gets its own code, without the policy");
  }
  Policy odd;
  odd.start = false;
  odd.refusal = 0x1234;  // not a failure: the host does not pass it on as one
  {
    Host host(fake, Marked(), odd, &app);
    int32_t status = 0;
    Check(!OpenBrokeredSession(app, kFlagNfcA, &status) && status == kAccessDenied,
          "refused: an unexpected answer becomes E_ACCESSDENIED");
  }
  Check(fake.Connects() == 0, "refused: still no card connected");
  Policy background;
  background.start = false;
  background.refusal = kRefusedNotForeground;  // the host: the app's window is not foreground
  {
    Host host(fake, Marked(), background, &app);
    int32_t status = 0;
    Check(!OpenBrokeredSession(app, kFlagNfcA, &status) && status == kRefusedNotForeground &&
              DescribeRefusal(status) != nullptr,
          "refused: not in the foreground reaches the app as its own code");
  }
}

void Malformed() {
  FakeBackend fake;
  fake.Insert();
  Policy policy;
  HANDLE app = INVALID_HANDLE_VALUE;
  {
    Host host(fake, Marked(), policy, &app);
    uint32_t hello[3] = {0x12345678, kBrokerVersion, kFlagNfcA};
    DWORD written = 0;
    WriteFile(app, hello, sizeof(hello), &written, nullptr);
    Check(host.Done(6000), "malformed: the host returns");
    CloseHandle(app);
  }
  Check(policy.starts == 0 && fake.Connects() == 0, "malformed: no policy, no card");
}

void Reading() {
  FakeBackend fake;
  fake.Insert();
  Policy policy;
  HANDLE app = INVALID_HANDLE_VALUE;
  Host host(fake, Marked(), policy, &app);
  int32_t status = 0;
  auto session = OpenBrokeredSession(app, kFlagNfcB, &status);
  Check(session && status == kScardSuccess, "reading: session started");
  if (!session) return;
  TagInfo tag;
  Check(session->NextTag(200, &tag) == kScardSuccess, "reading: tag delivered");
  Check(tag.serial != 0 && tag.type == CardType::kIso14443_4 && tag.id == kUid &&
            tag.historical == kHistorical,
        "reading: serial, type, id and historical bytes");
  const Bytes select = {0x00, 0xA4, 0x04, 0x00, 0x02, 0x3F, 0x00, 0x00};
  Bytes response;
  Check(session->Transceive(tag.serial, select, &response) == kScardSuccess &&
            response.size() == select.size() + 2 && response.back() == 0x00,
        "reading: the card's answer comes back");
  const size_t sent = fake.Transmitted();
  Check(session->Transceive(tag.serial, {0xFF, 0x82, 0x00, 0x00, 0x06}, &response) ==
                kScardInvalidParameter &&
            response.empty(),
        "reading: CLA FF refused");
  Check(session->Transceive(tag.serial, Bytes(kMaxTransceiveLength + 1, 0x00), &response) ==
            kScardInvalidParameter,
        "reading: longer than IsoDep's limit refused");
  Check(fake.Transmitted() == sent, "reading: refused commands never reach the card");
  Check(session->Transceive(tag.serial + 1, select, &response) == kScardRemovedCard,
        "reading: another serial is a lost tag");
  Check(session->Present(tag.serial) == kScardSuccess, "reading: present");
  Check(session->NextTag(30, &tag) == kScardTimeout, "reading: the same card is not delivered twice");

  fake.Remove();
  TagInfo gone;
  session->NextTag(30, &gone);
  Check(session->Present(tag.serial) == kScardRemovedCard, "reading: removed card is lost");
  fake.Insert();
  TagInfo again;
  Check(session->NextTag(200, &again) == kScardSuccess && again.serial > tag.serial,
        "reading: a returning card is a new tag");
  session.reset();
  Check(host.Done(2000), "reading: stop ends the host");
  bool reset = false;
  Check(fake.Disconnected(&reset) && reset, "reading: an exclusive card is reset on stop");
  Check(policy.finishes == 1 && policy.checks > 0, "reading: policy asked, session finished");
}

void Revoked() {
  FakeBackend fake;
  fake.Insert();
  fake.other_clients = 1;  // the reader is INUSE: the session shares the card
  Policy policy;
  HANDLE app = INVALID_HANDLE_VALUE;
  Host host(fake, Marked(), policy, &app);
  int32_t status = 0;
  auto session = OpenBrokeredSession(app, kFlagNfcA, &status);
  TagInfo tag;
  Check(session && session->NextTag(200, &tag) == kScardSuccess, "revoked: tag delivered");
  if (!session) return;
  policy.authorized = false;  // e.g. the app left the foreground
  Check(host.Done(2000), "revoked: the host ends the session by itself");
  bool reset = true;
  Check(fake.Disconnected(&reset) && !reset, "revoked: a shared card is released, not reset");
  Bytes response;
  const int32_t rc = session->Transceive(tag.serial, {0x00, 0xB0, 0x00, 0x00, 0x00}, &response);
  Check(rc == kBrokerLost || rc == kAccessDenied, "revoked: the app's next command fails");
  Check(session->NextTag(10, &tag) == kBrokerLost, "revoked: no more tags");
}

void RevokedAtDiscovery() {
  FakeBackend fake;
  Policy policy;
  HANDLE app = INVALID_HANDLE_VALUE;
  Host host(fake, Marked(), policy, &app);
  int32_t status = 0;
  auto session = OpenBrokeredSession(app, kFlagNfcA, &status);
  Check(session != nullptr, "discovery: session started");
  if (!session) return;
  // Refuse after the command arrives but before the tag goes out.
  std::thread later([&] {
    Sleep(20);
    fake.Insert();
    policy.authorized = false;
  });
  TagInfo tag;
  int32_t rc = kScardTimeout;
  for (int i = 0; i < 20 && rc == kScardTimeout; ++i) rc = session->NextTag(50, &tag);
  later.join();
  Check(rc == kAccessDenied || rc == kBrokerLost, "discovery: a refused session delivers no tag");
  Check(tag.serial == 0, "discovery: no tag fields");
  Check(host.Done(2000), "discovery: the host returns");
}

void NoPollingFlags() {
  FakeBackend fake;
  fake.Insert();
  Policy policy;
  HANDLE app = INVALID_HANDLE_VALUE;
  Host host(fake, Marked(), policy, &app);
  int32_t status = 0;
  auto session = OpenBrokeredSession(app, 0x4 /* NFC-F only */, &status);
  TagInfo tag;
  Check(session && session->NextTag(50, &tag) == kScardTimeout, "flags: NFC-F only finds nothing");
  Check(fake.Connects() == 0, "flags: nothing connected");
}

void UnmarkedReader() {
  FakeBackend fake;
  fake.Insert();
  Policy policy;
  HANDLE app = INVALID_HANDLE_VALUE;
  Host host(fake, ReaderPolicy{}, policy, &app);
  int32_t status = 0;
  auto session = OpenBrokeredSession(app, kFlagNfcA, &status);
  TagInfo tag;
  Check(session && session->NextTag(50, &tag) == kScardNoReadersAvailable,
        "unmarked: a contact-named reader without a marking is no NFC reader");
  Check(fake.Connects() == 0, "unmarked: nothing connected");
}

// The protected system server's question, answered by the desktop host.
uint32_t CountThroughHost(FakeBackend& fake, const ReaderPolicy& readers, int32_t* status) {
  HANDLE host = INVALID_HANDLE_VALUE, app = INVALID_HANDLE_VALUE;
  Check(PipePair(&host, &app), "count: pipe pair");
  std::thread serve([&] {
    ServeBrokeredReaderCount(host, fake, readers);
    CloseHandle(host);
  });
  uint32_t count = 99;
  *status = QueryBrokeredReaderCount(app, &count);
  serve.join();
  return count;
}

void ReaderCountQuery() {
  FakeBackend fake;
  fake.Insert();
  int32_t status = 0;
  Check(CountThroughHost(fake, Marked(), &status) == 1 && status == kScardSuccess,
        "count: a marked reader counts");
  Check(CountThroughHost(fake, ReaderPolicy{}, &status) == 0 && status == kScardSuccess,
        "count: an unmarked contact-named reader does not");
  fake.list_error = static_cast<int32_t>(0x00000005);
  Check(CountThroughHost(fake, Marked(), &status) == 0 && status == 5,
        "count: the host's failure reaches the system server, with no readers");
  Check(fake.Connects() == 0, "count: no card connected");
  uint32_t count = 7;
  Check(QueryBrokeredReaderCount(INVALID_HANDLE_VALUE, &count) == kBrokerLost && count == 0,
        "count: no broker, no readers");
  // A host that never answers: the query gives up instead of blocking the system server.
  HANDLE host = INVALID_HANDLE_VALUE, app = INVALID_HANDLE_VALUE;
  Check(PipePair(&host, &app), "count: pipe pair");
  const ULONGLONG started = GetTickCount64();
  Check(QueryBrokeredReaderCount(app, &count) == kBrokerLost && count == 0 &&
            GetTickCount64() - started < 8000,
        "count: a silent host is bounded");
  CloseHandle(host);
}

void Direct() {
  FakeBackend fake;
  fake.Insert();
  std::vector<std::string> readers;
  Check(ContactlessReaders(fake, Marked(), &readers) == kScardSuccess && readers.size() == 1,
        "direct: the marked reader is listed");
  Check(ContactlessReaders(fake, ReaderPolicy{}, &readers) == kScardSuccess && readers.empty(),
        "direct: unmarked, no reader");
  Check(fake.Connects() == 0, "direct: listing connects nothing");
  DirectSession session(fake, Marked(), kFlagNfcA);
  TagInfo first;
  Check(session.NextTag(200, &first) == kScardSuccess, "direct: tag");
  fake.Remove();
  fake.Insert();
  TagInfo second;
  Check(session.NextTag(200, &second) == kScardSuccess && second.serial != first.serial,
        "direct: a newer card replaces the tag");
  Bytes response;
  Check(session.Transceive(first.serial, {0x00, 0xB0, 0x00, 0x00, 0x00}, &response) ==
            kScardRemovedCard,
        "direct: the replaced tag is lost");
  Check(session.Transceive(second.serial, {0x00, 0xB0, 0x00, 0x00, 0x00}, &response) ==
            kScardSuccess,
        "direct: the new tag answers");
}

}  // namespace

int main() {
  Markings();
  Refused();
  Malformed();
  Reading();
  Revoked();
  RevokedAtDiscovery();
  NoPollingFlags();
  UnmarkedReader();
  ReaderCountQuery();
  Direct();
  if (g_failures != 0) {
    fprintf(stderr, "nfc_broker_test: %d of %d checks failed\n", g_failures, g_checks);
    return 1;
  }
  printf("nfc_broker_test all passed: %d checks\n", g_checks);
  return 0;
}
