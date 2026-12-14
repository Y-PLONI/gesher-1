// Copyright (C) 2026 The Gesher Authors. All Rights Reserved.
// See LICENSE for applicable terms.
// Measure the real native exception reserve around the actual sigaltstack
// entry points. Ordinary NDK overflow delivery is exercised separately by
// tests/exec/altstack_contract.c without changing its stack or retry policy.
#include <gesher/bionic_shim.h>

#include <windows.h>

#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <signal.h>

#if defined(__x86_64__)
#define SYSV __attribute__((sysv_abi))
#else
#define SYSV
#endif

namespace {
constexpr ULONG kRequiredGuarantee = 32 * 1024;
constexpr ULONG kLargerGuarantee = 64 * 1024;
constexpr size_t kAltSize = 64 * 1024;

// Bionic's LP64 stack_t has this same layout on both supported guest ABIs.
static_assert(sizeof(stack_t) == 24 && offsetof(stack_t, ss_sp) == 0 &&
              offsetof(stack_t, ss_flags) == 8 && offsetof(stack_t, ss_size) == 16);
using BionicStack = int(SYSV*)(const stack_t*, stack_t*);
using BionicError = int*(SYSV*)();
BionicStack bionic_stack;
BionicError bionic_error;

int BionicCall(const stack_t* in, stack_t* out) { return bionic_stack(in, out); }
int* BionicErrno() { return bionic_error(); }
int HostCall(const stack_t* in, stack_t* out) { return sigaltstack(in, out); }
int* HostErrno() { return &errno; }

struct Api {
  const char* route;
  int (*call)(const stack_t*, stack_t*);
  int* (*error)();
};
struct Scenario {
  Api api;
  bool larger;
};
std::atomic<int> assertions{0}, failures{0};
thread_local const char* route = "fixture";
thread_local const char* scenario = "setup";

bool Check(const char* name, bool pass) {
  assertions.fetch_add(1);
  if (!pass) failures.fetch_add(1);
  std::printf("SIGNAL_STACK_GUARANTEE_CHECK {\"route\":\"%s\",\"scenario\":\"%s\","
              "\"check\":\"%s\",\"pass\":%s}\n", route, scenario, name,
              pass ? "true" : "false");
  return pass;
}

ULONG NativeGuarantee() {
  ULONG value = 0;
  Check("read_actual_native_guarantee", SetThreadStackGuarantee(&value) != FALSE);
  return value;
}

bool Same(const stack_t& a, const stack_t& b) {
  return a.ss_sp == b.ss_sp && a.ss_size == b.ss_size && a.ss_flags == b.ss_flags;
}

stack_t Query(const Api& api) {
  stack_t stack{};
  Check("query_actual_registration", api.call(nullptr, &stack) == 0);
  return stack;
}

void Rejected(const Api& api, const stack_t& request, int expected_errno,
              const stack_t& current, ULONG guarantee, const char* label) {
  const stack_t sentinel{reinterpret_cast<void*>(0x1234), 0x5678, 0x9abc};
  stack_t previous = sentinel;
  *api.error() = 0;
  const int result = api.call(&request, &previous);
  const int error = *api.error();
  Check(label, result == -1 && error == expected_errno);
  Check("rejection_preserves_old_output", Same(previous, sentinel));
  Check("rejection_preserves_registration", Same(Query(api), current));
  Check("rejection_preserves_native_guarantee", NativeGuarantee() == guarantee);
}

DWORD WINAPI RunScenario(void* raw) {
  const auto& test = *static_cast<const Scenario*>(raw);
  const Api& api = test.api;
  route = api.route;
  scenario = test.larger ? "larger" : "default";
  if (test.larger) {
    ULONG reserve = kLargerGuarantee;
    if (!Check("establish_larger_actual_guarantee", SetThreadStackGuarantee(&reserve) != FALSE))
      return 1;
  }
  const ULONG before = NativeGuarantee();
  if (test.larger) Check("larger_guarantee_is_present", before >= kLargerGuarantee);
  const stack_t disabled = Query(api);
  Check("new_thread_registration_is_disabled", disabled.ss_sp == nullptr &&
        disabled.ss_size == 0 && disabled.ss_flags == SS_DISABLE);
  Check("query_does_not_reserve_native_stack", NativeGuarantee() == before);

  char* memory = static_cast<char*>(HeapAlloc(GetProcessHeap(), 0, 2 * kAltSize));
  if (!Check("allocate_real_alternate_stacks", memory != nullptr)) return 1;
  const stack_t first{memory, 0, kAltSize};
  const stack_t second{memory + kAltSize, 0, kAltSize};
  stack_t invalid = first;
  invalid.ss_flags = 0x10000000;
  Rejected(api, invalid, EINVAL, disabled, before, "invalid_flags_are_rejected");
  invalid = first;
  invalid.ss_size = 1;
  Rejected(api, invalid, ENOMEM, disabled, before, "small_stack_is_rejected");

  stack_t previous{};
  Check("activate_actual_alternate_stack", api.call(&first, &previous) == 0);
  Check("activation_returns_previous_registration", Same(previous, disabled));
  Check("activation_publishes_exact_registration", Same(Query(api), first));
  const ULONG after = NativeGuarantee();
  std::printf("SIGNAL_STACK_GUARANTEE_OBSERVATION {\"route\":\"%s\","
              "\"scenario\":\"%s\",\"before\":%lu,\"after\":%lu,\"required\":%lu}\n",
              route, scenario, before, after, kRequiredGuarantee);
  Check("activation_reserves_native_dispatch_room", after >= kRequiredGuarantee);
  Check("activation_preserves_larger_native_guarantee", after >= before);

  invalid = second;
  invalid.ss_flags = 0x10000000;
  Rejected(api, invalid, EINVAL, first, after, "invalid_replacement_is_rejected");
  Check("replace_actual_alternate_stack", api.call(&second, &previous) == 0);
  Check("replacement_returns_previous_registration", Same(previous, first));
  Check("replacement_publishes_exact_registration", Same(Query(api), second));
  Check("replacement_preserves_native_guarantee", NativeGuarantee() == after);

  const stack_t off{nullptr, SS_DISABLE, 0};
  Check("disable_actual_alternate_stack", api.call(&off, &previous) == 0);
  Check("disable_returns_previous_registration", Same(previous, second));
  Check("disable_clears_actual_registration", Same(Query(api), off));
  Check("disable_preserves_native_guarantee", NativeGuarantee() == after);
  Check("reenable_actual_alternate_stack", api.call(&first, &previous) == 0);
  Check("reenable_returns_disabled_registration", Same(previous, off));
  Check("reenable_publishes_exact_registration", Same(Query(api), first));
  Check("reenable_preserves_native_guarantee", NativeGuarantee() == after);
  Check("disable_before_freeing_alternate_memory", api.call(&off, nullptr) == 0);
  Check("release_actual_alternate_stacks", HeapFree(GetProcessHeap(), 0, memory) != FALSE);
  return 0;
}
}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  gesher::bionic::InstallBionicShim();
  bionic_stack = reinterpret_cast<BionicStack>(gesher::bionic::LookupBionicSymbol("sigaltstack"));
  bionic_error = reinterpret_cast<BionicError>(gesher::bionic::LookupBionicSymbol("__errno"));
  if (!Check("resolve_actual_bionic_exports", bionic_stack != nullptr && bionic_error != nullptr))
    return 1;
  const Scenario tests[] = {
      {{"host", HostCall, HostErrno}, false},
      {{"host", HostCall, HostErrno}, true},
      {{"bionic", BionicCall, BionicErrno}, false},
      {{"bionic", BionicCall, BionicErrno}, true},
  };
  for (const Scenario& test : tests) {
    HANDLE thread = CreateThread(nullptr, 512 * 1024, RunScenario,
                                const_cast<Scenario*>(&test), STACK_SIZE_PARAM_IS_A_RESERVATION,
                                nullptr);
    if (!Check("create_fresh_native_thread", thread != nullptr)) continue;
    const DWORD wait = WaitForSingleObject(thread, 30000);
    if (!Check("native_thread_completed", wait == WAIT_OBJECT_0)) {
      // Do not let a timed-out thread use scenario storage after main returns.
      TerminateProcess(GetCurrentProcess(), 1);
      return 1;
    }
    DWORD status = 1;
    Check("native_thread_exit_is_success", GetExitCodeThread(thread, &status) && status == 0);
    Check("close_native_thread_handle", CloseHandle(thread) != FALSE);
  }
  std::printf("SIGNAL_STACK_GUARANTEE_SUMMARY {\"checks\":%d,\"failures\":%d}\n",
              assertions.load(), failures.load());
  return failures.load() == 0 ? 0 : 1;
}
