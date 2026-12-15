// Copyright (C) 2026 The Gesher Authors; All rights reserved.
// Real WebView2 process-failure regression, isolated from ordinary applications.
//
// It runs the production Host (compat/webview/webview_host.cc, no COM mocks, no
// access to its internals) against the installed WebView2 Runtime and crashes
// its processes through the DevTools protocol, the way a failed process looks
// to the app:
//
//   1. A browser user-data folder of its own is configured, and the hidden
//      cookie/data service host (the "g_service" of Host::SetCookie and
//      GetCookies) is started and primed with a cookie BEFORE any visible Host.
//   2. Renderer: a visible Host loads local HTML (NavigateToString) and runs
//      JavaScript; DevTools "Page.crash" must produce the Host's own
//      kProcessFailed with COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_EXITED
//      (1), exactly one fatal failure and none of kind 0. The failed Host then
//      stays ALIVE for a bounded negative observation window (kReplayWindowMs,
//      messages pumped): no kReady, page, source, content, DOM or title event may
//      follow the failure, i.e. Gesher neither reloads nor recreates the failed
//      WebView by itself. Only then does the test do what an app that handled
//      the failure does: Destroy the Host and create a new one.
//   3. Browser: DevTools "Browser.crash" must produce kProcessFailed with
//      COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED (0); other kinds
//      may accompany it (the renderer dies with the browser) but kind 0 must be
//      seen. The same bounded observation runs on the failed visible Host, which
//      is still alive. After it (the failure callbacks have drained) ONE global
//      cookie read must succeed: the failed visible Host is still in the live
//      set, so this is what proves the live-host selection skips a WebView whose
//      browser process exited and replaces the dead hidden service host, instead
//      of answering from a dead browser. It is not retried. The test then
//      Destroys that Host, and with no ShutdownIdle anywhere in between (that
//      would reset the environment by itself) creates a new Host, which must reach
//      kReady and evaluate JavaScript in the new browser process.
//   4. With every visible Host destroyed (OnDestroyed seen), only the hidden
//      service host of step 3 is left: global cookie operations must still work
//      on it.
//
// The assertion is always the actual process event. The crash command itself
// may fail or never complete because the process it talks to dies, so its
// completion is only reported (also when the event does not come, to tell an
// unsupported command from a slow event). Missing runtime, a DevTools protocol without
// those crash commands, or a missing process event within its bound FAIL; the
// test never skips.
//
//   webview_process_failure_test.exe [directory for the browser user-data folder]
// Exit code 0 when everything passes, 1 on a failure, 2 when no runtime is
// installed. A failure ends the process at once (the browser processes of an
// isolated user-data folder go with it).
#include <windows.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <system_error>
#include <vector>

#include <WebView2.h>

#include "webview_host.h"

using gesher::webview::Host;
using gesher::webview::HostOptions;

static_assert(COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED == 0, "kind 0");
static_assert(COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_EXITED == 1, "kind 1");

namespace {

constexpr int32_t kBrowserProcessExited = 0;
constexpr int32_t kRenderProcessExited = 1;

constexpr DWORD kReadyMs = 90000;      // a first browser process on a cold runner
constexpr DWORD kPageMs = 30000;
constexpr DWORD kScriptMs = 20000;
constexpr DWORD kProcessFailedMs = 30000;
// The bounded negative observation after an actual failure: the failed Host is
// alive and its messages are pumped for this long. It is not a delay that hides
// an operation failing; an automatic reload or recreation would have to show
// up as an event within it.
constexpr DWORD kReplayWindowMs = 4000;
constexpr DWORD kDestroyMs = 30000;
constexpr DWORD kGlobalMs = 60000;     // may start a new hidden browser process
constexpr uint32_t kShutdownMs = 30000;

constexpr wchar_t kCookieUrl[] = L"https://gesher-process-failure.example/";
constexpr wchar_t kCookieDomain[] = L"gesher-process-failure.example";
constexpr wchar_t kPage[] =
    L"<!doctype html><html><head><title>gesher-process-failure</title></head>"
    L"<body style='margin:0;background:#00ff00'>alive</body></html>";
constexpr wchar_t kProbeScript[] =
    L"document.title + '|' + document.body.textContent + '|' + (40 + 2)";
constexpr wchar_t kProbeResult[] = L"\"gesher-process-failure|alive|42\"";

std::atomic<int64_t> g_next_id{1000};
int64_t NextId() { return g_next_id.fetch_add(1); }

[[noreturn]] void Fatal(const char* what) {
  std::printf("FAIL  webview process failure: %s (Win32 %lu)\n", what, GetLastError());
  std::fflush(stdout);
  // Not exit(): the WebView thread and its callbacks are still running.
  TerminateProcess(GetCurrentProcess(), 1);
  for (;;) Sleep(1000);
}

void Pass(const char* what) {
  std::printf("PASS  webview process failure: %s\n", what);
  std::fflush(stdout);
}

void Info(const std::wstring& what) {
  std::wprintf(L"INFO  webview process failure: %ls\n", what.c_str());
  std::fflush(stdout);
}

void Check(bool okay, const char* what) {
  if (!okay) Fatal(what);
}

// Waits for done() on this (the window's) thread, which keeps the Win32
// messages of the window the WebViews are children of flowing. Bounded; the
// condition is evaluated again, nothing is re-issued.
template <class Done>
bool WaitUntil(DWORD ms, Done done) {
  const ULONGLONG end = GetTickCount64() + ms;
  for (;;) {
    if (done()) return true;
    const ULONGLONG now = GetTickCount64();
    if (now >= end) return false;
    MsgWaitForMultipleObjects(0, nullptr, FALSE,
                              static_cast<DWORD>(std::min<ULONGLONG>(25, end - now)), QS_ALLINPUT);
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }
  }
}

// --- The global (cookie) callback: a plain function on the WebView thread ----

struct GlobalResult {
  int32_t type = 0;
  int32_t hr = 0;
  std::wstring text;
};
std::mutex g_global_mutex;
std::map<int64_t, GlobalResult> g_global_results;

void OnGlobal(int32_t type, int64_t id, int32_t arg, const std::wstring& a) {
  std::lock_guard<std::mutex> lock(g_global_mutex);
  g_global_results[id] = {type, arg, a};
}

bool TakeGlobal(int64_t id, GlobalResult* out) {
  std::lock_guard<std::mutex> lock(g_global_mutex);
  auto it = g_global_results.find(id);
  if (it == g_global_results.end()) return false;
  *out = it->second;
  g_global_results.erase(it);
  return true;
}

GlobalResult AwaitGlobal(int64_t id, const char* what) {
  GlobalResult result;
  if (!WaitUntil(kGlobalMs, [&] { return TakeGlobal(id, &result); })) Fatal(what);
  return result;
}

Host::Cookie MakeCookie(const wchar_t* name, const wchar_t* value) {
  Host::Cookie cookie;
  cookie.name = name;
  cookie.value = value;
  cookie.domain = kCookieDomain;
  cookie.path = L"/";
  return cookie;
}

void SetCookieOk(const wchar_t* name, const wchar_t* value, const char* what) {
  const int64_t id = NextId();
  Check(Host::SetCookie(kCookieUrl, MakeCookie(name, value), id), "SetCookie admitted");
  const GlobalResult result = AwaitGlobal(id, what);
  Check(result.type == gesher::webview::kGlobalDone && result.hr >= 0, what);
}

std::wstring GetCookiesOk(const char* what) {
  const int64_t id = NextId();
  Check(Host::GetCookies(kCookieUrl, id), "GetCookies admitted");
  const GlobalResult result = AwaitGlobal(id, what);
  Check(result.type == gesher::webview::kGlobalCookies && result.hr >= 0, what);
  return result.text;
}

// --- A visible Host's listener -----------------------------------------------

struct ProcessFailure {
  int32_t kind;
  std::wstring detail;
};

// Everything OnEvent sees is kept under the mutex for the waiting thread. A
// listener is deleted only after the WebView thread is joined (ShutdownIdle).
class TestListener final : public gesher::webview::Listener {
 public:
  void OnEvent(int32_t type, int64_t id, int32_t arg, const std::wstring& a,
               const std::wstring&, const std::wstring&, const std::vector<uint8_t>*) override {
    std::lock_guard<std::mutex> lock(mutex_);
    switch (type) {
      case gesher::webview::kReady:
        ++ready_;
        MarkActivityLocked(L"kReady");
        break;
      case gesher::webview::kFailed:
        failed_ = true;
        failed_hr_ = arg;
        failed_text_ = a;
        break;
      case gesher::webview::kPageStarted:
        MarkActivityLocked(L"kPageStarted");
        break;
      case gesher::webview::kPageFinished:
        ++finished_;
        last_finished_status_ = arg;
        MarkActivityLocked(L"kPageFinished");
        break;
      case gesher::webview::kSourceChanged:
        MarkActivityLocked(L"kSourceChanged");
        break;
      case gesher::webview::kContentLoading:
        MarkActivityLocked(L"kContentLoading");
        break;
      case gesher::webview::kDomContentLoaded:
        MarkActivityLocked(L"kDomContentLoaded");
        break;
      case gesher::webview::kTitle:
        MarkActivityLocked(L"kTitle");
        break;
      case gesher::webview::kScriptResult:
        scripts_[id] = {arg, a};
        break;
      case gesher::webview::kDevToolsResult:
        devtools_[id] = {arg, a};
        break;
      case gesher::webview::kProcessFailed:
        failures_.push_back({arg, a});
        break;
      default:
        break;
    }
  }
  bool OnNavigationStarting(const std::wstring&, bool, bool, int64_t) override { return false; }
  void OnResourceRequest(int64_t, const std::wstring&, const std::wstring&, const std::wstring&,
                         int32_t, bool) override {
    std::lock_guard<std::mutex> lock(mutex_);
    unexpected_ = true;  // nothing asks to intercept requests
  }
  std::wstring OnBridgeCall(const std::wstring&, const std::wstring&,
                            const std::wstring&) override {
    return L"{\"e\":\"unexpected\"}";
  }
  // The very last access: the object stays alive until the WebView thread ends.
  void OnDestroyed() override { destroyed_.store(true); }

  bool Ready() { std::lock_guard<std::mutex> lock(mutex_); return ready_ > 0 || failed_; }
  bool FailedToCreate(int32_t* hr, std::wstring* text) {
    std::lock_guard<std::mutex> lock(mutex_);
    *hr = failed_hr_;
    *text = failed_text_;
    return failed_;
  }
  bool Finished(int32_t* status) {
    std::lock_guard<std::mutex> lock(mutex_);
    *status = last_finished_status_;
    return finished_ > 0;
  }
  bool Script(int64_t id, int32_t* hr, std::wstring* json) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = scripts_.find(id);
    if (it == scripts_.end()) return false;
    *hr = it->second.hr;
    *json = it->second.json;
    return true;
  }
  bool DevTools(int64_t id, int32_t* hr, std::wstring* json) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = devtools_.find(id);
    if (it == devtools_.end()) return false;
    *hr = it->second.hr;
    *json = it->second.json;
    return true;
  }
  bool HasFailure(int32_t kind, std::wstring* detail) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const ProcessFailure& f : failures_) {
      if (f.kind == kind) {
        *detail = f.detail;
        return true;
      }
    }
    return false;
  }
  std::wstring Failures() {
    std::lock_guard<std::mutex> lock(mutex_);
    std::wstring out;
    for (const ProcessFailure& f : failures_) {
      out += L" [kind " + std::to_wstring(f.kind) + L": " + f.detail + L"]";
    }
    return out.empty() ? L" none" : out;
  }
  size_t FailureCount() { std::lock_guard<std::mutex> lock(mutex_); return failures_.size(); }
  size_t FailureCount(int32_t kind) {
    std::lock_guard<std::mutex> lock(mutex_);
    return static_cast<size_t>(std::count_if(
        failures_.begin(), failures_.end(), [&](const ProcessFailure& f) { return f.kind == kind; }));
  }
  // A ready, navigation, source, content, DOM or title event after a process
  // failure: Gesher recreating or reloading the failed WebView by itself.
  bool ReplayedAfterFailure() { std::lock_guard<std::mutex> lock(mutex_); return replayed_; }
  std::wstring ReplayedWhat() { std::lock_guard<std::mutex> lock(mutex_); return replayed_what_; }
  bool Unexpected() { std::lock_guard<std::mutex> lock(mutex_); return unexpected_; }
  bool Destroyed() const { return destroyed_.load(); }

 private:
  struct Result {
    int32_t hr;
    std::wstring json;
  };
  void MarkActivityLocked(const wchar_t* what) {
    if (failures_.empty()) return;
    if (!replayed_) replayed_what_ = what;
    replayed_ = true;
  }

  std::mutex mutex_;
  int ready_ = 0;
  int finished_ = 0;
  int32_t last_finished_status_ = 0;
  bool failed_ = false;
  int32_t failed_hr_ = 0;
  std::wstring failed_text_;
  bool replayed_ = false;
  std::wstring replayed_what_;
  bool unexpected_ = false;
  std::map<int64_t, Result> scripts_;
  std::map<int64_t, Result> devtools_;
  std::vector<ProcessFailure> failures_;
  std::atomic<bool> destroyed_{false};
};

std::vector<std::unique_ptr<TestListener>> g_listeners;  // freed after the thread joined

struct Visible {
  Host* host = nullptr;
  TestListener* listener = nullptr;
};

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
  return DefWindowProcW(hwnd, msg, wparam, lparam);
}

// A visible Host in the window: ready, the local page loaded and JavaScript
// evaluated (so everything it needs from the runtime really works).
Visible StartVisible(HWND hwnd, const char* label) {
  g_listeners.push_back(std::make_unique<TestListener>());
  Visible v;
  v.listener = g_listeners.back().get();
  HostOptions options;
  options.parent = hwnd;
  v.host = Host::Create(v.listener, options);
  Check(v.host != nullptr, "Host::Create admitted the visible host");
  v.host->SetBounds(hwnd, 0, 0, 400, 300, 0, 0, 400, 300, true);

  int32_t hr = 0;
  std::wstring text;
  if (!WaitUntil(kReadyMs, [&] { return v.listener->Ready(); })) Fatal("kReady did not arrive");
  if (v.listener->FailedToCreate(&hr, &text)) {
    std::wprintf(L"FAIL  webview process failure: %hs host failed to create, hr 0x%08lx: %ls\n",
                 label, static_cast<unsigned long>(hr), text.c_str());
    std::fflush(stdout);
    TerminateProcess(GetCurrentProcess(), 1);
  }

  v.host->NavigateToString(kPage);
  int32_t status = 0;
  if (!WaitUntil(kPageMs, [&] { return v.listener->Finished(&status); }))
    Fatal("NavigateToString did not finish");
  Check(status == -1, "NavigateToString finished successfully");

  const int64_t script = NextId();
  v.host->ExecuteScript(kProbeScript, script);
  std::wstring json;
  if (!WaitUntil(kScriptMs, [&] { return v.listener->Script(script, &hr, &json); }))
    Fatal("JavaScript result did not arrive");
  if (hr < 0 || json != kProbeResult) {
    std::wprintf(L"FAIL  webview process failure: %hs script hr 0x%08lx result %ls\n", label,
                 static_cast<unsigned long>(hr), json.c_str());
    std::fflush(stdout);
    TerminateProcess(GetCurrentProcess(), 1);
  }
  return v;
}

// Destroy as an app that handled the failure does, then wait for OnDestroyed.
void DestroyVisible(Visible* v, const char* what) {
  TestListener* listener = v->listener;
  v->host->Destroy();  // deletes the Host object
  v->host = nullptr;
  if (!WaitUntil(kDestroyMs, [&] { return listener->Destroyed(); })) Fatal(what);
}

// The crash command's own completion may be an error, or never come: the
// process answering it dies. Only reported.
void ReportCrashCommand(TestListener* listener, int64_t id, const wchar_t* method) {
  int32_t hr = 0;
  std::wstring json;
  if (listener->DevTools(id, &hr, &json)) {
    wchar_t code[16];
    swprintf(code, 16, L"0x%08lx", static_cast<unsigned long>(hr));
    Info(std::wstring(method) + L" completion: hr " + code + L" " + json.substr(0, 160));
  } else {
    Info(std::wstring(method) + L" completion: none (the process died first)");
  }
}

[[noreturn]] void FailNoProcessEvent(TestListener* listener, int64_t id, const wchar_t* method,
                                     const wchar_t* expected) {
  ReportCrashCommand(listener, id, method);  // an unsupported command shows here
  std::wprintf(L"FAIL  webview process failure: %ls produced no %ls kProcessFailed; events:%ls\n",
               method, expected, listener->Failures().c_str());
  std::fflush(stdout);
  TerminateProcess(GetCurrentProcess(), 1);
  for (;;) Sleep(1000);
}

// The bounded negative observation on the failed Host, which is still alive:
// pumps messages for kReplayWindowMs and fails if it replays anything.
void ObserveNoReplay(TestListener* listener, const char* what) {
  if (WaitUntil(kReplayWindowMs, [&] { return listener->ReplayedAfterFailure(); })) {
    std::wprintf(L"FAIL  webview process failure: %hs: %ls arrived after the process failure "
                 L"(automatic reload or recreation); events:%ls\n", what,
                 listener->ReplayedWhat().c_str(), listener->Failures().c_str());
    std::fflush(stdout);
    TerminateProcess(GetCurrentProcess(), 1);
  }
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
  CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  HRESULT hr = S_OK;
  const std::wstring version = Host::RuntimeVersion(&hr);
  if (version.empty()) {
    std::printf("FAIL  webview process failure: no WebView2 Runtime (hr 0x%08lx)\n",
                static_cast<unsigned long>(hr));
    return 2;
  }
  std::wprintf(L"PASS  webview process failure: the loader finds the WebView2 Runtime %ls\n",
               version.c_str());

  // A user-data folder of this run alone: the crashes affect no other process.
  std::wstring root;
  if (argc > 1) {
    root = argv[1];
  } else {
    wchar_t temp[MAX_PATH + 1];
    const DWORD n = GetTempPathW(MAX_PATH, temp);
    Check(n > 0 && n <= MAX_PATH, "locate the temporary directory");
    root.assign(temp, n);
  }
  if (!root.empty() && root.back() != L'\\' && root.back() != L'/') root += L'\\';
  const std::wstring user_data = root + L"gesher-process-failure-" +
                                 std::to_wstring(GetCurrentProcessId()) + L"-" +
                                 std::to_wstring(GetTickCount64());
  Host::Configure(user_data, L"");
  Host::SetGlobalCallback(&OnGlobal);

  // 1. The hidden service host exists, with a cookie, before any visible Host.
  SetCookieOk(L"gesher_before", L"primed", "prime the hidden service host with a cookie");
  const std::wstring primed = GetCookiesOk("read the primed cookie");
  Check(primed.find(L"gesher_before=primed") != std::wstring::npos,
        "the hidden service host returns its primed cookie");
  Pass("hidden cookie service host primed before any visible host");

  WNDCLASSEXW wc = {};
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = WndProc;
  wc.hInstance = GetModuleHandleW(nullptr);
  wc.lpszClassName = L"GesherWebViewProcessFailure";
  Check(RegisterClassExW(&wc) != 0, "register the window class");
  HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"Gesher WebView2 process failure",
                              WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, 50, 50, 460, 380, nullptr,
                              nullptr, wc.hInstance, nullptr);
  Check(hwnd != nullptr, "create the window");
  ShowWindow(hwnd, SW_SHOWNOACTIVATE);
  UpdateWindow(hwnd);

  // 2. Renderer process failure.
  Visible renderer = StartVisible(hwnd, "renderer");
  Pass("visible host: ready, local HTML navigated, JavaScript evaluated");
  const int64_t page_crash = NextId();
  renderer.host->CallDevTools(L"Page.crash", L"{}", page_crash);
  std::wstring detail;
  if (!WaitUntil(kProcessFailedMs,
                 [&] { return renderer.listener->HasFailure(kRenderProcessExited, &detail); })) {
    FailNoProcessEvent(renderer.listener, page_crash, L"Page.crash", L"renderer (kind 1)");
  }
  Info(L"renderer failure (kind 1): " + detail);
  Pass("Page.crash produced the actual renderer kProcessFailed (kind 1)");
  // The failed Host stays alive: nothing may reload or recreate it.
  ObserveNoReplay(renderer.listener, "renderer failure, Host alive");
  ReportCrashCommand(renderer.listener, page_crash, L"Page.crash");
  Check(renderer.listener->FailureCount(kRenderProcessExited) == 1,
        "a renderer crash produced exactly one fatal renderer failure");
  Check(renderer.listener->FailureCount(kBrowserProcessExited) == 0,
        "a renderer crash did not end the browser process");
  Check(!renderer.listener->Unexpected(), "no unexpected request interception");
  Pass("the failed renderer host stayed alive for the observation window; nothing replayed");
  DestroyVisible(&renderer, "OnDestroyed after the renderer failure");
  Check(!renderer.listener->ReplayedAfterFailure(),
        "no automatic page replay or recreation after the renderer host was destroyed");
  Check(renderer.listener->FailureCount(kRenderProcessExited) == 1 &&
            renderer.listener->FailureCount(kBrowserProcessExited) == 0,
        "no further fatal failure after the renderer host was destroyed");
  Pass("the failed host was Destroyed explicitly afterwards");

  Visible recreated = StartVisible(hwnd, "recreated after renderer");
  Pass("a new host created after the renderer failure is ready and evaluates JavaScript");

  // 3. Browser process failure, on the recreated host; the environment is not
  // reset by anything but the process event (no ShutdownIdle below).
  const int64_t browser_crash = NextId();
  recreated.host->CallDevTools(L"Browser.crash", L"{}", browser_crash);
  if (!WaitUntil(kProcessFailedMs,
                 [&] { return recreated.listener->HasFailure(kBrowserProcessExited, &detail); })) {
    FailNoProcessEvent(recreated.listener, browser_crash, L"Browser.crash", L"browser (kind 0)");
  }
  Info(L"browser failure (kind 0): " + detail);
  Pass("Browser.crash produced the actual browser kProcessFailed (kind 0)");
  ObserveNoReplay(recreated.listener, "browser failure, Host alive");
  ReportCrashCommand(recreated.listener, browser_crash, L"Browser.crash");
  Info(L"all process failures of the browser crash:" + recreated.listener->Failures());
  Check(recreated.listener->HasFailure(kBrowserProcessExited, &detail),
        "the browser failure is still the observed kind 0 failure");
  Check(!recreated.listener->Unexpected(), "no unexpected request interception");

  // The failed visible Host is still alive and in the live set, and the
  // callbacks of the dead processes have drained. ONE global read, not retried:
  // it must skip this Host (its browser process exited), replace the dead hidden
  // service host and succeed.
  const std::wstring during = GetCookiesOk("global cookie read while a failed visible host is alive");
  Info(L"cookies from the replacement service host: " + during);
  Pass("a global cookie read succeeded while the failed visible host was alive");
  Check(!recreated.listener->ReplayedAfterFailure(),
        "the global cookie operation did not make the failed host replay anything");

  DestroyVisible(&recreated, "OnDestroyed after the browser failure");
  Check(!recreated.listener->ReplayedAfterFailure(),
        "no automatic page replay or recreation after the browser host was destroyed");
  Check(!recreated.listener->Unexpected(), "no unexpected request interception");
  Pass("the host of the dead browser was Destroyed explicitly afterwards; nothing replayed or recreated");

  // A new host after the actual browser death: a new environment and browser
  // process, with no ShutdownIdle in between.
  Visible after_browser = StartVisible(hwnd, "created after browser");
  Pass("a new host after the browser process died is ready and evaluates JavaScript");
  // Its readiness and JavaScript came through the new environment, after the
  // old hidden service host's process failure callback has been delivered.
  DestroyVisible(&after_browser, "OnDestroyed of the host created after the browser failure");
  Check(!after_browser.listener->Unexpected(), "no unexpected request interception");
  Check(after_browser.listener->FailureCount() == 0,
        "the new browser process reported no process failure");

  // 4. No visible Host is left: the replacement hidden service host (step 3)
  // answers on its own, with a cookie of its own.
  const std::wstring after = GetCookiesOk("global cookie read with only the hidden service host");
  Info(L"cookies from the replacement service host: " + after);
  SetCookieOk(L"gesher_after", L"replaced", "set a cookie on the replacement service host");
  const std::wstring replaced = GetCookiesOk("read the cookie of the replacement service host");
  Check(replaced.find(L"gesher_after=replaced") != std::wstring::npos,
        "the replacement service host returns its own cookie");
  Pass("the replacement hidden service host works with no visible host");

  // Final cleanup: the window, the WebView thread and the folder.
  DestroyWindow(hwnd);
  const int shutdown = Host::ShutdownIdle(kShutdownMs);
  if (shutdown != 1) {
    std::printf("FAIL  webview process failure: ShutdownIdle returned %d (1 expected)\n", shutdown);
    std::fflush(stdout);
    TerminateProcess(GetCurrentProcess(), 1);
  }
  Pass("every host destroyed and the WebView thread joined (ShutdownIdle 1)");
  g_listeners.clear();
  // The runtime's last processes may still hold the folder for a moment.
  std::error_code ec;
  for (int i = 0; i < 40; ++i) {
    std::filesystem::remove_all(std::filesystem::path(user_data), ec);
    if (!ec && !std::filesystem::exists(std::filesystem::path(user_data), ec)) break;
    Sleep(250);
  }
  if (std::filesystem::exists(std::filesystem::path(user_data), ec)) {
    Info(L"the temporary user-data folder could not be removed: " + user_data);
  }
  std::puts("PASS  webview process failure: real renderer and browser process failures, explicit "
            "recreation and hidden service replacement");
  return 0;
}
