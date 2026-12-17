# Copyright (C) 2026 The Gesher Authors
# All rights reserved.
#
# The installed, protected WebView process-failure notice and its consented restart
# (PR #859, docs/app-crash-notices.md), end to end on the installed product:
#
#   installed gesher-app.exe -> protected authority (Dispatch kReportWebViewFailure ->
#   Serve -> Reap after exit code 1 -> AuthorityLaunch::CreateDesktop) -> the installed
#   gesher-launch.exe notice under the authority-created desktop token -> Close / X /
#   uninstall / shutdown start nothing, Restart starts the installed gesher-app.exe
#   `launch PACKAGE` in the same custom profile.
#
# The app is the real webapp.apk fixture (tests/apps/webapp), admitted as any APK is,
# running ProcessFailureActivity$RendererUnhandled: its own WebView2 renderer is killed
# through the real CDP host, the real Java provider's onRenderProcessGone returns false,
# and the app ends with exit code 1. Nothing here edits production code, the policy
# environment, the ACLs of the private realm or a runner/GitHub setting.
#
# Run it on the elevated, interactive, disposable CI host after the installer, the
# protected authority service and the machine WebView2 runtime are in place. It never
# skips: a missing authority, runtime, window or notice fails. A separate GESHER_PROFILE
# keeps every other fixture's device and data untouched; everything it creates is
# removed again through gesher-app (uninstall, shutdown) before it returns.
#
# Progress and bounds: a line is printed (and appended to EVIDENCE/progress.log) before
# each case and each wait, with its deadline and the processes it concerns. Every case
# runs before one overall deadline (-TimeoutMinutes); the cleanup after it has its own
# (-CleanupMinutes). A wait for something to happen ends at that deadline and fails
# saying so; a window in which nothing may happen is never shortened: the gate fails
# instead. EVIDENCE/case-NAME.json is written when a case starts ("running") and again
# when it ends, so a case that never ends is still named; once the setup checks have
# passed, a case the gate never reached is written as "not-run".
#Requires -PSEdition Core
param(
    [Parameter(Mandatory)][string] $RuntimeDirectory,
    [Parameter(Mandatory)][string] $Apk,
    [Parameter(Mandatory)][string] $EvidenceDirectory,
    [ValidateSet('close', 'close-window', 'uninstall', 'shutdown', 'restart')]
    [string[]] $Cases = @('close', 'close-window', 'uninstall', 'shutdown', 'restart'),
    [ValidateRange(1, 240)][int] $TimeoutMinutes = 20,
    [ValidateRange(1, 60)][int] $CleanupMinutes = 8
)
$ErrorActionPreference = 'Stop'
$package = 'com.gesher.webapp'
$failureActivity = 'com.gesher.webapp.ProcessFailureActivity$RendererUnhandled'
$restartActivityMarker = 'WebActivity onResume'
# The fixture's own lines (ProcessFailureActivity), written by the app process itself.
$crashMarker = 'WebView process fixture: crashing renderer background=false'
$callbackMarker = 'WebView process fixture: onRenderProcessGone handled=false background=false'
$failureMarker = 'com.gesher.app.webview.WebViewProcessFailure'
# Win32 dialog ids of the notice (compat/windows/host_dialog_theme.h): the restart offer
# is IDYES (Restart app) and IDCANCEL (Close, the default); the plain notice has IDOK only.
$idOk = 1; $idCancel = 2; $idYes = 6
$wmClose = 0x0010

$runtime = (Resolve-Path -LiteralPath $RuntimeDirectory).Path
$apkPath = (Resolve-Path -LiteralPath $Apk).Path
$gesherApp = Join-Path $runtime 'gesher-app.exe'
$gesherLaunch = Join-Path $runtime 'gesher-launch.exe'
foreach ($required in $gesherApp, $gesherLaunch) {
    if (-not (Test-Path -LiteralPath $required -PathType Leaf)) { throw "The installed runtime has no $required" }
}
$null = New-Item -ItemType Directory -Force $EvidenceDirectory
$evidence = (Resolve-Path -LiteralPath $EvidenceDirectory).Path
. (Join-Path $PSScriptRoot 'PrivateRuntimeLogs.ps1')
if (-not ('PortableRuntimeProcess' -as [type])) {
    Add-Type -Path (Join-Path $PSScriptRoot '../helpers/PortableRuntimeProcess.cs')
}

function Fail([string] $Message) { throw "WebView protected restart: $Message" }
$script:Started = [DateTime]::UtcNow
$script:Deadline = $script:Started.AddMinutes($TimeoutMinutes)
$script:DeadlineSource = "-TimeoutMinutes $TimeoutMinutes"
$script:Phase = 'setup'
$script:Progress = Join-Path $evidence 'progress.log'
function Format-Utc([DateTime] $Time) { $Time.ToString('HH:mm:ss') + 'Z' }
function Step([string] $Message) {
    $now = [DateTime]::UtcNow
    $elapsed = $now - $script:Started
    $line = 'INFO  webview restart: {0} +{1:00}:{2:00} [{3}] {4}' -f (Format-Utc $now), [int][Math]::Floor($elapsed.TotalMinutes), $elapsed.Seconds, $script:Phase, $Message
    Write-Host $line
    try { [IO.File]::AppendAllText($script:Progress, $line + [Environment]::NewLine) } catch { Write-Host "INFO  webview restart: progress.log not written: $_" }
}
function Format-Pids([hashtable] $Pids) {
    if (-not $Pids -or -not $Pids.Count) { return '' }
    '; ' + (($Pids.GetEnumerator() | Sort-Object Key | ForEach-Object { "$($_.Key) $(if ($null -eq $_.Value -or "$($_.Value)" -eq '') { '-' } else { $_.Value -join ',' })" }) -join ', ')
}
# Announces a wait and gives its end: the requested length, or the overall deadline if
# that comes first. With -Window the whole length is required (nothing may happen in
# it), so a deadline that would shorten it fails the gate instead.
function Start-Wait([string] $What, [int] $Seconds, [hashtable] $Pids = @{}, [switch] $Window) {
    $now = [DateTime]::UtcNow
    $remaining = ($script:Deadline - $now).TotalSeconds
    if ($remaining -le 0) {
        Fail "the deadline $(Format-Utc $script:Deadline) ($($script:DeadlineSource)) passed before waiting for $What$(Format-Pids $Pids)"
    }
    if ($Window -and $remaining -lt $Seconds) {
        Fail "the deadline $(Format-Utc $script:Deadline) ($($script:DeadlineSource)) leaves $([int]$remaining) s, less than the $Seconds s needed to observe $What$(Format-Pids $Pids)"
    }
    $capped = $remaining -lt $Seconds
    $until = if ($capped) { $script:Deadline } else { $now.AddSeconds($Seconds) }
    Step ("{0} {1} s (until {2}{3}) for {4}{5}" -f $(if ($Window) { 'observing' } else { 'waiting up to' }),
        [int][Math]::Ceiling(($until - $now).TotalSeconds), (Format-Utc $until),
        $(if ($capped) { ', the deadline' } else { '' }), $What, (Format-Pids $Pids))
    [pscustomobject]@{ What = $What; Seconds = $Seconds; Until = $until; Capped = $capped }
}
function Test-WaitOver($Wait) { [DateTime]::UtcNow -ge $Wait.Until }
function Get-WaitMilliseconds($Wait) { [int][Math]::Max(0, [Math]::Ceiling(($Wait.Until - [DateTime]::UtcNow).TotalMilliseconds)) }
# "within N s", and if the overall deadline cut the wait short, that too.
function Get-WaitLimit($Wait) {
    if ($Wait.Capped) { "within $($Wait.Seconds) s: the deadline $(Format-Utc $script:Deadline) ($($script:DeadlineSource)) ended the wait first" }
    else { "within $($Wait.Seconds) s" }
}
$script:Summary = [ordered]@{}
function Pass([string] $Message) {
    Write-Host "PASS  webview restart: $Message"
    if ($env:GITHUB_STEP_SUMMARY) { "PASS  installer: $Message" | Out-File -Append -Encoding utf8 $env:GITHUB_STEP_SUMMARY }
}

# --- The CI host: elevated, interactive, WebView2 present, authority installed ------------
$principal = [Security.Principal.WindowsPrincipal]::new([Security.Principal.WindowsIdentity]::GetCurrent())
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    Fail 'the gate observes private processes and logs, so it needs the elevated disposable CI host'
}
$currentSession = [Diagnostics.Process]::GetCurrentProcess().SessionId
if ($currentSession -eq 0 -or -not [Environment]::UserInteractive) {
    Fail "this host has no interactive desktop session (session $currentSession); the notice cannot be shown"
}
$currentSid = [Security.Principal.WindowsIdentity]::GetCurrent().User.Value
$webViewClient = '{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}'
$machineWebView = foreach ($key in "HKLM:\SOFTWARE\Microsoft\EdgeUpdate\Clients\$webViewClient",
                                   "HKLM:\SOFTWARE\WOW6432Node\Microsoft\EdgeUpdate\Clients\$webViewClient") {
    $version = (Get-ItemProperty -LiteralPath $key -Name pv -ErrorAction SilentlyContinue).pv
    if ($version -and $version -ne '0.0.0.0') { $version }
}
if (-not $machineWebView) { Fail 'the machine WebView2 runtime the protected account needs is not installed' }

$cimSeconds = 30
# The service is manual-start: its image and runtime directory are known from the
# installation; a notice can only come from it while it runs (-Running).
function Get-Authority([switch] $Running) {
    # Every WMI query is bounded: an unbounded one could outlast the step.
    $service = Get-CimInstance Win32_Service -Filter "Name = 'GesherUsbAuthority'" -OperationTimeoutSec $cimSeconds
    if (-not $service -or $service.StartName -ine 'LocalSystem' -or $service.PathName -notmatch '^"([^"]+)"(?:\s|$)') {
        Fail 'the installed LocalSystem protected authority service is not installed'
    }
    $image = $Matches[1]
    if ($Running -and ($service.State -ne 'Running' -or $service.ProcessId -le 0)) {
        Fail "the installed protected authority service is not running (state $($service.State))"
    }
    [pscustomobject]@{ ProcessId = [int]$service.ProcessId; Image = $image
        Runtime = Join-Path (Split-Path -Parent $image) 'runtime' }
}

Add-Type -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;

public sealed class GesherWindowInfo { public IntPtr Handle; public int Pid; public string ClassName; public bool Visible; }
public sealed class GesherControlInfo { public IntPtr Handle; public int Id; public string ClassName; public string Text; }
public sealed class GesherProcessInfo { public int Pid; public int Parent; public long Created; public string Name; public string Image; }

// Elevated CI-only observation of the exact processes of this one gate.
public static class GesherWebViewRestart {
    delegate bool EnumProc(IntPtr window, IntPtr parameter);
    [StructLayout(LayoutKind.Sequential)] struct Luid { public uint Low; public int High; }
    [StructLayout(LayoutKind.Sequential)] struct Privileges { public uint Count; public Luid Id; public uint Attributes; }
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    struct ProcessEntry {
        public uint Size, Usage, ProcessId; public IntPtr DefaultHeap; public uint ModuleId, Threads, ParentProcessId;
        public int PriorityClass; public uint Flags;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 260)] public string ExeFile;
    }
    [DllImport("kernel32.dll", SetLastError = true)] static extern IntPtr OpenProcess(uint access, bool inherit, int pid);
    [DllImport("kernel32.dll")] static extern IntPtr GetCurrentProcess();
    [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr handle);
    [DllImport("kernel32.dll", SetLastError = true)] static extern uint WaitForSingleObject(IntPtr handle, int timeout);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool GetExitCodeProcess(IntPtr process, out uint code);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool GetProcessTimes(IntPtr process, out long created, out long exited, out long kernel, out long user);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool TerminateProcess(IntPtr process, uint code);
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern bool QueryFullProcessImageNameW(IntPtr process, uint flags, StringBuilder image, ref uint size);
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern uint GetLongPathNameW(string path, StringBuilder result, uint size);
    [DllImport("kernel32.dll", SetLastError = true)] static extern IntPtr CreateToolhelp32Snapshot(uint flags, uint pid);
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode)] static extern bool Process32FirstW(IntPtr snapshot, ref ProcessEntry entry);
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode)] static extern bool Process32NextW(IntPtr snapshot, ref ProcessEntry entry);
    [DllImport("kernel32.dll")] static extern IntPtr LocalFree(IntPtr memory);
    [DllImport("ntdll.dll")] static extern int NtQueryInformationProcess(IntPtr process, int kind, IntPtr buffer, int length, out int returned);
    [DllImport("advapi32.dll", SetLastError = true)] static extern bool OpenProcessToken(IntPtr process, uint access, out IntPtr token);
    [DllImport("advapi32.dll", SetLastError = true)] static extern bool GetTokenInformation(IntPtr token, int kind, IntPtr buffer, int length, out int needed);
    [DllImport("advapi32.dll", SetLastError = true)] static extern bool IsTokenRestricted(IntPtr token);
    [DllImport("advapi32.dll", SetLastError = true)] static extern bool ConvertSidToStringSidW(IntPtr sid, out IntPtr text);
    [DllImport("advapi32.dll")] static extern IntPtr GetSidSubAuthorityCount(IntPtr sid);
    [DllImport("advapi32.dll")] static extern IntPtr GetSidSubAuthority(IntPtr sid, uint index);
    [DllImport("advapi32.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern bool LookupPrivilegeValueW(string system, string name, out Luid luid);
    [DllImport("advapi32.dll", SetLastError = true)] static extern bool AdjustTokenPrivileges(IntPtr token, bool disable, ref Privileges state, uint size, out Privileges previous, out uint returned);
    [DllImport("user32.dll")] static extern bool EnumWindows(EnumProc callback, IntPtr parameter);
    [DllImport("user32.dll")] static extern bool EnumChildWindows(IntPtr parent, EnumProc callback, IntPtr parameter);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr window, out int pid);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetClassNameW(IntPtr window, StringBuilder text, int capacity);
    [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr window);
    [DllImport("user32.dll")] static extern int GetDlgCtrlID(IntPtr window);
    [DllImport("user32.dll")] static extern IntPtr GetDlgItem(IntPtr dialog, int id);
    [DllImport("user32.dll", SetLastError = true)] static extern bool PostMessageW(IntPtr window, uint message, IntPtr wParam, IntPtr lParam);
    [DllImport("user32.dll", EntryPoint = "SendMessageTimeoutW", CharSet = CharSet.Unicode, SetLastError = true)]
    static extern IntPtr SendMessageTimeoutText(IntPtr window, uint message, IntPtr capacity, StringBuilder text, uint flags, uint timeout, out UIntPtr result);

    // The elevated observer is not an ordinary desktop client: the service-owned app
    // process is SYSTEM-only. Enable SeDebugPrivilege only around the one query and
    // restore the exact previous state (as tests/windows/shell/InstalledAppIsolationChecks.ps1).
    sealed class DebugScope : IDisposable {
        IntPtr token; Privileges previous;
        public DebugScope() {
            if (!OpenProcessToken(GetCurrentProcess(), 0x28, out token)) throw new Win32Exception();
            try {
                Luid luid;
                if (!LookupPrivilegeValueW(null, "SeDebugPrivilege", out luid)) throw new Win32Exception();
                var enabled = new Privileges { Count = 1, Id = luid, Attributes = 2 };
                uint returned;
                if (!AdjustTokenPrivileges(token, false, ref enabled, (uint)Marshal.SizeOf(typeof(Privileges)), out previous, out returned)) throw new Win32Exception();
                int error = Marshal.GetLastWin32Error();
                if (error != 0) throw new Win32Exception(error, "Enable debug privilege for elevated test observation");
            } catch { CloseHandle(token); token = IntPtr.Zero; throw; }
        }
        public void Dispose() {
            if (token == IntPtr.Zero) return;
            try {
                Privileges ignored; uint returned;
                if (previous.Count != 0) {
                    if (!AdjustTokenPrivileges(token, false, ref previous, (uint)Marshal.SizeOf(typeof(Privileges)), out ignored, out returned)) throw new Win32Exception();
                    int error = Marshal.GetLastWin32Error();
                    if (error != 0) throw new Win32Exception(error, "Restore elevated test observer privilege");
                }
            } finally { CloseHandle(token); token = IntPtr.Zero; }
        }
    }

    // QUERY_LIMITED_INFORMATION | SYNCHRONIZE: exit code, times, token, wait. Retained
    // so that the exact process object is observed, never a reused id.
    public static IntPtr Open(int pid) {
        IntPtr process = OpenProcess(0x101000, false, pid);
        if (process != IntPtr.Zero) return process;
        int plain = Marshal.GetLastWin32Error();
        if (plain != 5) throw new Win32Exception(plain, "Open process " + pid);
        using (new DebugScope()) {
            process = OpenProcess(0x101000, false, pid);
            if (process == IntPtr.Zero) throw new Win32Exception(Marshal.GetLastWin32Error(), "Open protected process " + pid);
        }
        return process;
    }
    public static void Close(IntPtr process) { if (process != IntPtr.Zero) CloseHandle(process); }
    public static bool Exited(IntPtr process, int timeout) {
        uint state = WaitForSingleObject(process, timeout);
        if (state == 0xffffffff) throw new Win32Exception();
        return state == 0;
    }
    // STILL_ACTIVE (259) while it runs.
    public static uint ExitCode(IntPtr process) {
        uint code;
        if (!GetExitCodeProcess(process, out code)) throw new Win32Exception();
        return code;
    }
    // {creation, exit} as FILETIME values; the exit time is zero while it runs.
    public static long[] Times(IntPtr process) {
        long created, exited, kernel, user;
        if (!GetProcessTimes(process, out created, out exited, out kernel, out user)) throw new Win32Exception();
        return new[] { created, exited };
    }
    public static string HandleImage(IntPtr process) {
        var image = new StringBuilder(32768); uint size = (uint)image.Capacity;
        return QueryFullProcessImageNameW(process, 0, image, ref size) ? image.ToString() : "";
    }
    // The authority creates the processes it starts, the app and its desktop notice alike,
    // with a SYSTEM-only DACL (AuthorityLaunch's object policy): a plain open is denied, so
    // the observer retries with SeDebugPrivilege, enabled around that one open only.
    // Zero when the process is gone or still cannot be opened.
    static IntPtr OpenObserved(uint access, int pid) {
        IntPtr process = OpenProcess(access, false, pid);
        if (process != IntPtr.Zero || Marshal.GetLastWin32Error() != 5) return process;
        using (new DebugScope()) return OpenProcess(access, false, pid);
    }
    public static string ImagePath(int pid) {
        IntPtr process = OpenObserved(0x1000, pid);
        if (process == IntPtr.Zero) return "";
        try { return HandleImage(process); } finally { CloseHandle(process); }
    }
    // The process's own command line (ProcessCommandLineInformation), read through the same
    // observed open rather than through WMI, whose provider is not this gate's debug-enabled
    // token. "" when the process is gone or cannot be read.
    public static string CommandLine(int pid) {
        IntPtr process = OpenObserved(0x1000, pid);
        if (process == IntPtr.Zero) return "";
        try {
            int needed;
            NtQueryInformationProcess(process, 60, IntPtr.Zero, 0, out needed);
            if (needed <= 0 || needed > (1 << 20)) return "";
            IntPtr buffer = Marshal.AllocHGlobal(needed);
            try {
                if (NtQueryInformationProcess(process, 60, buffer, needed, out needed) != 0) return "";
                int bytes = (ushort)Marshal.ReadInt16(buffer);
                IntPtr text = Marshal.ReadIntPtr(buffer, IntPtr.Size);
                return bytes == 0 || text == IntPtr.Zero ? "" : Marshal.PtrToStringUni(text, bytes / 2);
            } finally { Marshal.FreeHGlobal(buffer); }
        } finally { CloseHandle(process); }
    }
    public static string LongPath(string path) {
        var result = new StringBuilder(32768);
        uint length = GetLongPathNameW(path, result, (uint)result.Capacity);
        return length == 0 || length >= result.Capacity ? path : result.ToString();
    }
    // Only an exact, already verified process of this gate (a stuck notice): its identity is
    // re-checked against the creation time retained when it was verified.
    public static bool TerminateExact(int pid, long created) {
        IntPtr process = OpenObserved(0x101001, pid);
        if (process == IntPtr.Zero) return false;
        try {
            long birth, exited, kernel, user;
            if (!GetProcessTimes(process, out birth, out exited, out kernel, out user) || birth != created) return false;
            return TerminateProcess(process, 1);
        } finally { CloseHandle(process); }
    }

    static string TokenSid(IntPtr token, int kind) {
        int needed;
        GetTokenInformation(token, kind, IntPtr.Zero, 0, out needed);
        IntPtr buffer = Marshal.AllocHGlobal(needed);
        try {
            if (!GetTokenInformation(token, kind, buffer, needed, out needed)) throw new Win32Exception();
            IntPtr sid = Marshal.ReadIntPtr(buffer), text;
            if (!ConvertSidToStringSidW(sid, out text)) throw new Win32Exception();
            try { return Marshal.PtrToStringUni(text); } finally { LocalFree(text); }
        } finally { Marshal.FreeHGlobal(buffer); }
    }
    static uint TokenUInt(IntPtr token, int kind) {
        IntPtr buffer = Marshal.AllocHGlobal(4); int written;
        try {
            if (!GetTokenInformation(token, kind, buffer, 4, out written)) throw new Win32Exception();
            return (uint)Marshal.ReadInt32(buffer);
        } finally { Marshal.FreeHGlobal(buffer); }
    }
    static uint IntegrityRid(IntPtr token) {
        int needed;
        GetTokenInformation(token, 25, IntPtr.Zero, 0, out needed);
        IntPtr buffer = Marshal.AllocHGlobal(needed);
        try {
            if (!GetTokenInformation(token, 25, buffer, needed, out needed)) throw new Win32Exception();
            IntPtr sid = Marshal.ReadIntPtr(buffer);
            int count = Marshal.ReadByte(GetSidSubAuthorityCount(sid));
            return (uint)Marshal.ReadInt32(GetSidSubAuthority(sid, (uint)(count - 1)));
        } finally { Marshal.FreeHGlobal(buffer); }
    }
    // key=value lines of the process's token: the user, the session, AppContainer,
    // elevation, restriction and the mandatory integrity level (0x2000 is Medium).
    public static string[] TokenFacts(IntPtr process) {
        using (new DebugScope()) {
            IntPtr token;
            if (!OpenProcessToken(process, 8, out token)) throw new Win32Exception();
            try {
                return new[] {
                    "user=" + TokenSid(token, 1),
                    "session=" + TokenUInt(token, 12),
                    "appcontainer=" + TokenUInt(token, 29),
                    "elevated=" + TokenUInt(token, 20),
                    "restricted=" + (IsTokenRestricted(token) ? 1 : 0),
                    "integrity=0x" + IntegrityRid(token).ToString("x")
                };
            } finally { CloseHandle(token); }
        }
    }

    public static GesherWindowInfo[] TopWindows() {
        var list = new List<GesherWindowInfo>();
        EnumProc visit = delegate (IntPtr window, IntPtr unused) {
            int pid; GetWindowThreadProcessId(window, out pid);
            var name = new StringBuilder(256); GetClassNameW(window, name, name.Capacity);
            list.Add(new GesherWindowInfo { Handle = window, Pid = pid, ClassName = name.ToString(), Visible = IsWindowVisible(window) });
            return true;
        };
        EnumWindows(visit, IntPtr.Zero);
        GC.KeepAlive(visit);
        return list.ToArray();
    }
    // The dialog's children with their control ids and live text. GetWindowText cannot
    // read another process's EDIT contents; WM_GETTEXT is marshalled by Windows and bounded.
    public static GesherControlInfo[] Controls(IntPtr dialog) {
        var list = new List<GesherControlInfo>();
        EnumProc visit = delegate (IntPtr child, IntPtr unused) {
            var name = new StringBuilder(256); GetClassNameW(child, name, name.Capacity);
            var text = new StringBuilder(16384); UIntPtr result;
            string value = SendMessageTimeoutText(child, 0x000D, (IntPtr)text.Capacity, text, 0x3, 1000, out result) != IntPtr.Zero
                ? text.ToString() : "";
            list.Add(new GesherControlInfo { Handle = child, Id = GetDlgCtrlID(child), ClassName = name.ToString(), Text = value });
            return true;
        };
        EnumChildWindows(dialog, visit, IntPtr.Zero);
        GC.KeepAlive(visit);
        return list.ToArray();
    }
    // BM_CLICK on the dialog's own button: its real click handler runs and answers the dialog.
    public static bool Click(IntPtr dialog, int id) {
        IntPtr button = GetDlgItem(dialog, id);
        return button != IntPtr.Zero && PostMessageW(button, 0x00F5, IntPtr.Zero, IntPtr.Zero);
    }
    public static bool Post(IntPtr window, uint message) { return PostMessageW(window, message, IntPtr.Zero, IntPtr.Zero); }

    // Every process that starts while it runs: id, parent, creation time and image, so
    // that "the notice started nothing before Restart" and "Restart ran the installed
    // gesher-app.exe as the notice's own child" are observed, not assumed.
    public sealed class Watch : IDisposable {
        readonly object gate = new object();
        readonly List<GesherProcessInfo> seen = new List<GesherProcessInfo>();
        readonly HashSet<int> alive = new HashSet<int>();
        readonly Thread thread;
        volatile bool stop;
        public Watch() { thread = new Thread(Run); thread.IsBackground = true; thread.Start(); }
        void Run() { while (!stop) { try { Scan(); } catch (Exception) { } Thread.Sleep(20); } }
        void Scan() {
            IntPtr snapshot = CreateToolhelp32Snapshot(2, 0);
            if (snapshot == new IntPtr(-1)) return;
            var current = new HashSet<int>();
            try {
                var entry = new ProcessEntry();
                entry.Size = (uint)Marshal.SizeOf(typeof(ProcessEntry));
                bool more = Process32FirstW(snapshot, ref entry);
                while (more) {
                    int pid = (int)entry.ProcessId;
                    current.Add(pid);
                    if (!alive.Contains(pid)) Record(pid, (int)entry.ParentProcessId, entry.ExeFile);
                    more = Process32NextW(snapshot, ref entry);
                }
            } finally { CloseHandle(snapshot); }
            alive.IntersectWith(current);
        }
        void Record(int pid, int parent, string name) {
            var item = new GesherProcessInfo { Pid = pid, Parent = parent, Name = name, Image = "" };
            IntPtr process = OpenProcess(0x1000, false, pid);
            if (process != IntPtr.Zero) {
                try {
                    long created, exited, kernel, user;
                    if (GetProcessTimes(process, out created, out exited, out kernel, out user)) item.Created = created;
                    item.Image = HandleImage(process);
                } finally { CloseHandle(process); }
            }
            lock (gate) { seen.Add(item); }
            alive.Add(pid);
        }
        // Processes created after `root` (same id and creation time) through parent links.
        public GesherProcessInfo[] Descendants(int root, long created) {
            lock (gate) {
                var pids = new List<int> { root };
                var times = new List<long> { created };
                var result = new List<GesherProcessInfo>();
                bool grew = true;
                while (grew) {
                    grew = false;
                    foreach (var item in seen) {
                        if (result.Contains(item)) continue;
                        for (int i = 0; i < pids.Count; i++) {
                            if (item.Parent == pids[i] && item.Created >= times[i]) {
                                result.Add(item); pids.Add(item.Pid); times.Add(item.Created); grew = true; break;
                            }
                        }
                    }
                }
                return result.ToArray();
            }
        }
        // Processes with this image name that were created at or after a FILETIME.
        public GesherProcessInfo[] Since(long fileTime, string name) {
            lock (gate) {
                var result = new List<GesherProcessInfo>();
                foreach (var item in seen) {
                    if (item.Created >= fileTime && string.Equals(item.Name, name, StringComparison.OrdinalIgnoreCase)) result.Add(item);
                }
                return result.ToArray();
            }
        }
        public void Dispose() { stop = true; thread.Join(2000); }
    }
}
'@

# --- Constants of the isolated profile ---------------------------------------------------
# The installed launcher requires GESHER_PROFILE on its own drive. Hosted
# runners put RUNNER_TEMP on D: while this installed runtime is on C:.
# Use the desktop user's actual local app-data directory, so the medium-token
# notice and its ordinary launcher can also access the isolated test profile.
$profileParent = [Environment]::GetFolderPath([Environment+SpecialFolder]::LocalApplicationData)
if (-not $profileParent -or [IO.Path]::GetPathRoot($profileParent) -ine [IO.Path]::GetPathRoot($runtime)) {
    Fail 'the desktop local app-data directory must be on the installed runtime drive for this gate'
}
$customProfile = Join-Path $profileParent ('gesher-webview-restart-' + [guid]::NewGuid().ToString('N').Substring(0, 8))
$null = New-Item -ItemType Directory -Force $customProfile
$customRealm = Get-GesherPrivateRealmForTest $customProfile
$defaultRealm = Get-GesherPrivateRealmForTest ''
$launchImage = [GesherWebViewRestart]::LongPath($gesherLaunch)
$appImage = [GesherWebViewRestart]::LongPath($gesherApp)
$offerEnglish = 'not saved before it closed is lost'
$offerHebrew = [regex]::Unescape('\u05db\u05dc \u05de\u05d4 \u05e9\u05dc\u05d0 \u05e0\u05e9\u05de\u05e8 \u05dc\u05e4\u05e0\u05d9 \u05e9\u05e0\u05e1\u05d2\u05e8\u05d4 \u05d0\u05d1\u05d3')
$deviceEnglish = 'export the Gesher logs from the Control Center'
$deviceHebrew = [regex]::Unescape('\u05dc\u05d9\u05d9\u05e6\u05d0 \u05d0\u05ea \u05d9\u05d5\u05de\u05e0\u05d9 \u05d2\u05e9\u05e8')
$restartLabels = @('Restart app', [regex]::Unescape('\u05d4\u05e4\u05e2\u05dc\u05d4 \u05de\u05d7\u05d3\u05e9'))
$closeLabels = @('Close', [regex]::Unescape('\u05e1\u05d2\u05d9\u05e8\u05d4'))

$script:Handles = [Collections.Generic.List[IntPtr]]::new()
$script:Watch = $null
$script:Notices = [Collections.Generic.List[object]]::new()
# Every gesher-app command this gate started; the cleanup ends any still running.
$script:Runs = [Collections.Generic.List[object]]::new()

# --- Logs: the elevated test host's sanctioned read of the private realm ----------------
function Read-SharedText([string] $Path) {
    $stream = [IO.File]::Open($Path, [IO.FileMode]::Open, [IO.FileAccess]::Read,
        [IO.FileShare]::ReadWrite -bor [IO.FileShare]::Delete)
    try {
        $reader = [IO.StreamReader]::new($stream, [Text.Encoding]::UTF8)
        try { return $reader.ReadToEnd() } finally { $reader.Dispose() }
    } finally { $stream.Dispose() }
}
function Get-AppLog {
    $path = Get-GesherPrivateAppLogForTest $package $customProfile -AllowMissing
    $text = ''
    if ($path -and (Test-Path -LiteralPath $path -PathType Leaf)) { $text = Read-SharedText $path }
    [pscustomobject]@{ Path = $path; Text = $text }
}
function New-LogMark { $log = Get-AppLog; [pscustomobject]@{ Path = $log.Path; Length = $log.Text.Length } }
function Get-LogSince($Mark) {
    $log = Get-AppLog
    # A reinstall gets a new installation owner and so a new log; a rotated one starts over.
    if ($log.Path -ne $Mark.Path -or $log.Text.Length -lt $Mark.Length) { return $log.Text }
    return $log.Text.Substring($Mark.Length)
}
function Get-AppProcessLines([string] $Text) {
    @([regex]::Matches($Text, 'app process for ' + [regex]::Escape($package) + ': pid (\d+), start seq (\d+)'))
}

# --- The installed gesher-app.exe, in the isolated profile --------------------------------
function Start-GesherCommand([string] $Label, [string[]] $Arguments) {
    # Nothing new is started past the deadline (the cases' or the cleanup's).
    if ([DateTime]::UtcNow -ge $script:Deadline) {
        Fail "the deadline $(Format-Utc $script:Deadline) ($($script:DeadlineSource)) passed before gesher-app $($Arguments -join ' ') ($Label) could start; it was not started"
    }
    $log = Join-Path $evidence "$Label.log"
    $quoted = ($Arguments | ForEach-Object { '"' + $_ + '"' }) -join ' '
    $start = [Diagnostics.ProcessStartInfo]::new($env:ComSpec, ('/d /s /c ""{0}" {1} > "{2}" 2>&1"' -f $gesherApp, $quoted, $log))
    $start.UseShellExecute = $false
    $start.CreateNoWindow = $true
    # What the CI step set for its own headless runs must not reach this one; the
    # desktop notice's launch has none of it either.
    foreach ($name in 'GESHER_APP_WINDOW', 'GESHER_CRASH_DIALOGS', 'GESHER_LOG_EXECUTION',
                      'GESHER_LAUNCH_DETACH', 'GESHER_PORTABLE') {
        [void]$start.Environment.Remove($name)
    }
    $start.Environment['GESHER_PROFILE'] = $customProfile
    $start.Environment['GESHER_SHORTCUTS'] = '0'
    $process = [Diagnostics.Process]::Start($start)
    Step "started gesher-app $($Arguments -join ' ') ($Label; cmd pid $($process.Id), output $log)"
    $run = [pscustomobject]@{ Process = $process; Log = $log; Label = $Label; Ended = $false }
    $script:Runs.Add($run)
    $run
}
# Ends a command of this gate: only its own cmd.exe and the gesher-app.exe client under
# it. The device and the notice are the authority's processes, never children of it.
# Says what happened: "it had already ended (exit N)", "it was ended" or "ending it
# failed: ...". Kill does not throw for a process that has already exited.
function Stop-GesherCommand($Run) {
    if ($Run.Process.HasExited) {
        $code = try { $Run.Process.ExitCode } catch { 'unknown' }
        return "it had already ended (exit $code)"
    }
    try { $Run.Process.Kill($true); $Run.Ended = $true; 'it was ended' }
    catch { "ending it failed: $($_.Exception.Message)" }
}
function Wait-GesherCommand($Run, [int] $Seconds, [int[]] $Exit = @(0)) {
    $ended = $false
    $stopped = $null
    try {
        $wait = Start-Wait "$($Run.Label) to finish" $Seconds @{ cmd = $Run.Process.Id }
        $ended = $Run.Process.WaitForExit((Get-WaitMilliseconds $wait))
    } catch {
        # The deadline passed between its start and this wait: it is ended too.
        $stopped = Stop-GesherCommand $Run
        throw "$($_.Exception.Message); $stopped (see $($Run.Log))"
    } finally {
        # A command that did not end in time is ended before the gate fails.
        if (-not $ended -and -not $stopped) { $stopped = Stop-GesherCommand $Run }
    }
    if (-not $ended) { Fail "$($Run.Label) did not finish $(Get-WaitLimit $wait); $stopped (cmd pid $($Run.Process.Id); see $($Run.Log))" }
    [void]$Run.Process.WaitForExit()
    $text = if (Test-Path -LiteralPath $Run.Log) { Get-Content -Raw -LiteralPath $Run.Log } else { '' }
    if ($Exit -notcontains $Run.Process.ExitCode) { Fail "$($Run.Label) exited $($Run.Process.ExitCode): $text" }
    $text
}
function Install-Fixture([string] $Label) {
    $run = Start-GesherCommand $Label @('install', $apkPath)
    $out = Wait-GesherCommand $run 300
    # This is the public CLI, which converts the private tab-delimited receipt
    # to one readable confirmation line (private_device_launcher.cc).
    if ($out -notmatch ('(?m)^installed ' + [regex]::Escape($package) + '\r?$')) { Fail "install did not report $package`: $out" }
}
function Get-DevicePids {
    $state = Join-Path $customRealm 'data\system\gesher-device'
    if (-not (Test-Path -LiteralPath $state)) { return @() }
    $found = foreach ($line in Get-Content -LiteralPath $state) {
        if ($line -match '^(system_server|servicemanager|binderd)=(\d+)$') { [int]$Matches[2] }
    }
    @($found | Where-Object { $_ -and (Get-Process -Id $_ -ErrorAction SilentlyContinue) })
}

# --- The failing app: the exact process, its exit code and its end time -----------------
function Invoke-FailureRun([string] $Label) {
    $authority = Get-Authority
    $mark = New-LogMark
    $run = Start-GesherCommand "$Label-launch" @('launch', $package, '--window', '--activity', $failureActivity)
    $pattern = 'app process for ' + [regex]::Escape($package) + ': pid (\d+), start seq (\d+)'
    $wait = Start-Wait 'the failing app process to start' 300 @{ authority = $authority.ProcessId; cmd = $run.Process.Id }
    $match = $null
    while ($true) {
        $match = [regex]::Match((Get-LogSince $mark), $pattern)
        if ($match.Success) { break }
        if ($run.Process.HasExited) { Fail "$Label`: the launch ended (exit $($run.Process.ExitCode)) before the app process started: $(Get-Content -Raw -LiteralPath $run.Log)" }
        if (Test-WaitOver $wait) { Fail "$Label`: no app process started $(Get-WaitLimit $wait)" }
        Start-Sleep -Milliseconds 100
    }
    $appPid = [int]$match.Groups[1].Value
    Step "app process $appPid started (launch cmd pid $($run.Process.Id))"
    try { $handle = [GesherWebViewRestart]::Open($appPid) }
    catch { Fail "$Label`: could not retain app process ${appPid}: $($_.Exception.Message)" }
    $script:Handles.Add($handle)
    $image = [GesherWebViewRestart]::LongPath([GesherWebViewRestart]::HandleImage($handle))
    $expectedImage = [GesherWebViewRestart]::LongPath((Join-Path $authority.Runtime 'dalvikvm.exe'))
    if ($image -ine $expectedImage) { Fail "$Label`: app process $appPid is '$image', not the protected runtime's $expectedImage" }
    $times = [GesherWebViewRestart]::Times($handle)
    # The app ends by itself (the ordinary uncaught-failure exit); nobody kills it here.
    $wait = Start-Wait 'the app to end by itself after its renderer is killed' 240 @{ app = $appPid; authority = $authority.ProcessId; cmd = $run.Process.Id }
    while (-not [GesherWebViewRestart]::Exited($handle, 100)) {
        if (Test-WaitOver $wait) { Fail "$Label`: app process $appPid did not end $(Get-WaitLimit $wait) of its start: $(Get-LogSince $mark)" }
    }
    $times = [GesherWebViewRestart]::Times($handle)
    $code = [GesherWebViewRestart]::ExitCode($handle)
    Step "app process $appPid ended with exit code $code"
    $text = ''
    $wait = Start-Wait "the app's renderer, callback and failure lines in its log" 15 @{ app = $appPid }
    do {
        $text = Get-LogSince $mark
        $have = $text.Contains($crashMarker) -and $text.Contains($callbackMarker) -and $text.Contains($failureMarker)
        if (-not $have) { Start-Sleep -Milliseconds 200 }
    } while (-not $have -and -not (Test-WaitOver $wait))
    Write-Evidence "$Label-app.log" $text
    if ($code -ne 1) { Fail "$Label`: the app process exited with $code, not 1 (the ordinary uncaught-failure exit)`n$text" }
    foreach ($need in $crashMarker, $callbackMarker, $failureMarker) {
        if (-not $text.Contains($need)) { Fail "$Label`: the app's log lacks '$need' $(Get-WaitLimit $wait) of its end (the real renderer failure through the Java provider)`n$text" }
    }
    if ($text -match 'crash notice unavailable') { Fail "$Label`: the authority refused the report and the app fell back to its own notice`n$text" }
    Step "$Label`: app pid $appPid ended with exit code 1 (renderer killed through CDP, onRenderProcessGone returned false)"
    [pscustomobject]@{ Label = $Label; Mark = $mark; Handle = $handle; Pid = $appPid; Created = $times[0]; Exited = $times[1]
        ExitCode = $code; Launch = $run; AppLines = @(Get-AppProcessLines $text).Count; Authority = $authority.ProcessId }
}
function Write-Evidence([string] $Name, [string] $Text) { [IO.File]::WriteAllText((Join-Path $evidence $Name), $Text) }

# --- The notice, from the authority ----------------------------------------------------------
function Get-NoticeWindows {
    foreach ($window in [GesherWebViewRestart]::TopWindows()) {
        if (-not $window.Visible -or $window.ClassName -ne '#32770') { continue }
        $image = [GesherWebViewRestart]::ImagePath($window.Pid)
        if ($image -and [GesherWebViewRestart]::LongPath($image) -ieq $launchImage) { $window }
    }
}
function Get-NoticeText($Controls) { (@($Controls) | ForEach-Object { $_.Text }) -join "`n" }
function Wait-Notice([string] $Label, [int] $Seconds, [hashtable] $Pids = @{}) {
    $wait = Start-Wait "the authority's desktop notice for $package" $Seconds $Pids
    while (-not (Test-WaitOver $wait)) {
        foreach ($window in @(Get-NoticeWindows)) {
            $controls = @([GesherWebViewRestart]::Controls($window.Handle))
            if ((Get-NoticeText $controls).Contains($package)) {
                # The dialog's body and buttons are created in turn: settle on the buttons,
                # never past the deadline.
                $settle = [DateTime]::UtcNow.AddSeconds(5)
                if ($script:Deadline -lt $settle) { $settle = $script:Deadline }
                while (-not ($controls | Where-Object { $_.Id -in $idOk, $idYes, $idCancel }) -and [DateTime]::UtcNow -lt $settle) {
                    Start-Sleep -Milliseconds 100
                    $controls = @([GesherWebViewRestart]::Controls($window.Handle))
                }
                Step "notice window 0x$($window.Handle.ToString('x')) of process $($window.Pid) found"
                return [pscustomobject]@{ Window = $window; Controls = $controls; Text = (Get-NoticeText $controls) }
            }
        }
        Start-Sleep -Milliseconds 100
    }
    # The authority records why it could not start the notice (a static phase and Win32
    # status, runtime.app-failure-notice) in the realm's own startup record, not the app's log.
    $record = Join-Path (Join-Path $customRealm 'logs') 'protected-startup.log'
    $recorded = if (Test-Path -LiteralPath $record -PathType Leaf) {
        "`nthe realm's startup record ($record, last written $((Get-Item -LiteralPath $record).LastWriteTimeUtc.ToString('o'))):`n" + ((Get-Content -LiteralPath $record -Tail 5 -ErrorAction SilentlyContinue) -join "`n")
    } else { "`nno startup record in the realm ($record)" }
    Fail "$Label`: no desktop notice for $package appeared $(Get-WaitLimit $wait) of the app's end (the authority's Reap -> CreateDesktop launch)$(Format-Pids $Pids)$recorded"
}
function Find-Control($Notice, [int] $Id) { @($Notice.Controls | Where-Object { $_.Id -eq $Id }) | Select-Object -First 1 }

# The notice is the authority's: the installed gesher-launch.exe with the fixed command,
# created by the authority service after the exact app process ended, under the desktop
# user's ordinary token, offering Restart app / Close.
function Confirm-AuthorityNotice($Failure, $Notice) {
    $label = $Failure.Label
    $authority = Get-Authority -Running
    $noticePid = $Notice.Window.Pid
    $info = Get-CimInstance Win32_Process -Filter "ProcessId=$noticePid" -OperationTimeoutSec $cimSeconds
    if (-not $info) { Fail "$label`: the notice process $noticePid is gone" }
    # The authority's notice is SYSTEM-only: read its command line through the observed open.
    $command = [GesherWebViewRestart]::CommandLine($noticePid)
    if (-not $command) { $command = "$($info.CommandLine)" }
    if ($command -notmatch '^"?([^"]+?)"?\s+--app-crash\s+(\S+)\s+(\S+)\s*$' -or
        [GesherWebViewRestart]::LongPath($Matches[1]) -ine $launchImage -or $Matches[2] -cne $package -or $Matches[3] -cne 'webview-restart') {
        Fail "$label`: the notice's command line is not the authority's fixed '--app-crash $package webview-restart': $command"
    }
    $others = @(Get-CimInstance Win32_Process -Filter "Name = 'gesher-launch.exe'" -OperationTimeoutSec $cimSeconds |
        ForEach-Object { $line = [GesherWebViewRestart]::CommandLine([int]$_.ProcessId); if ($line) { $line } else { "$($_.CommandLine)" } } |
        Where-Object { $_ -match '--app-crash' -and $_ -match [regex]::Escape($package) })
    if ($others.Count -ne 1) { Fail "$label`: expected exactly the authority's notice, found: $($others -join ' | ')" }
    if ([int]$info.ParentProcessId -ne $authority.ProcessId) {
        Fail "$label`: the notice's parent is process $($info.ParentProcessId), not the authority service $($authority.ProcessId)"
    }
    try { $handle = [GesherWebViewRestart]::Open($noticePid) } catch { Fail "$label`: could not retain the notice $noticePid`: $($_.Exception.Message)" }
    $script:Handles.Add($handle)
    $created = ([GesherWebViewRestart]::Times($handle))[0]
    if ($Failure.Exited -le 0 -or $created -lt $Failure.Exited) {
        Fail "$label`: the notice was created ($created) before the exact app process had ended ($($Failure.Exited))"
    }
    if ([GesherWebViewRestart]::Exited($handle, 0)) { Fail "$label`: the notice already ended" }
    $facts = @{}
    foreach ($line in [GesherWebViewRestart]::TokenFacts($handle)) { $key, $value = $line -split '=', 2; $facts[$key] = $value }
    if ($facts.appcontainer -ne '0' -or $facts.restricted -ne '0' -or $facts.integrity -ne '0x2000' -or
        $facts.user -ne $currentSid -or $facts.session -ne "$currentSession") {
        Fail "$label`: the notice's token is not the interactive desktop user's ordinary token: $(($facts.GetEnumerator() | ForEach-Object { "$($_.Key)=$($_.Value)" }) -join ', ') (expected user $currentSid, session $currentSession)"
    }
    # The window station / logon SID check of the notice (GesherInteractiveDesktopUser) is
    # what offers Restart: without it the notice is the plain OK-only form.
    $yes = Find-Control $Notice $idYes
    $no = Find-Control $Notice $idCancel
    if (-not $yes -or -not $no -or (Find-Control $Notice $idOk)) {
        Fail "$label`: the notice has no Restart app / Close offer (controls: $(($Notice.Controls | ForEach-Object { "$($_.Id):$($_.ClassName)" }) -join ', ')). Under the authority's token the desktop-user check (logon SID against the window station's user) or gesher-app's presence failed, so only OK is offered: $($Notice.Text)"
    }
    if ($yes.Text.Trim() -notin $restartLabels -or $no.Text.Trim() -notin $closeLabels) {
        Fail "$label`: unexpected button labels '$($yes.Text)' / '$($no.Text)'"
    }
    $text = $Notice.Text
    if (-not ($text.Contains($offerEnglish) -or $text.Contains($offerHebrew)) -or
        -not ($text.Contains($deviceEnglish) -or $text.Contains($deviceHebrew))) {
        Fail "$label`: the notice lacks the unsaved-data warning or the device form's log pointer: $text"
    }
    if ($text -match '[A-Za-z]:\\' -or $text -match 'crash\.log') { Fail "$label`: the device form must not show a report path: $text" }
    # The authority's environment: the desktop user's own, with the device's custom profile
    # without inheriting the CI step or the guest process environment.
    $environment = [PortableRuntimeProcess]::ReadEnvironment([uint32]$noticePid)
    $profileEntry = @($environment | Where-Object { $_ -like 'GESHER_PROFILE=*' })
    if ($profileEntry.Count -ne 1 -or $profileEntry[0].Substring('GESHER_PROFILE='.Length).TrimEnd('\') -ine $customProfile.TrimEnd('\')) {
        Fail "$label`: the notice's GESHER_PROFILE is '$($profileEntry -join ';')', not the custom profile $customProfile"
    }
    $leaked = @($environment | Where-Object { $_ -match '^(GESHER_(SANDBOX|REQUIRE_BOOT_IMAGE|APP_WINDOW|BINDER|APP_PACKAGE|SHORTCUTS)|ANDROID_(DATA|ROOT|ART_ROOT|I18N_ROOT|TZDATA_ROOT))=' })
    if ($leaked) { Fail "$label`: the notice inherited variables of the CI step or the app: $($leaked -join '; ')" }
    $detail = [ordered]@{ pid = $noticePid; parent = [int]$info.ParentProcessId; authority = $authority.ProcessId
        command = $command; created = $created; appExited = $Failure.Exited; token = $facts; text = $text
        buttons = @($yes.Text, $no.Text); profile = $profileEntry[0] }
    Write-Evidence "$label-notice.json" ($detail | ConvertTo-Json -Depth 5)
    $script:Summary[$label] = $detail
    $script:Notices.Add([pscustomobject]@{ Pid = $noticePid; Created = $created })
    [pscustomobject]@{ Window = $Notice.Window; Controls = $Notice.Controls; Text = $text
        Pid = $noticePid; Created = $created; Handle = $handle }
}

# Nothing child-like exists while the notice waits for the user: no process of the notice,
# no new app process, no new gesher-app.exe launcher.
function Confirm-NothingStarted($Failure, $Notice, [int] $Seconds, [string] $Reason) {
    $label = $Failure.Label
    $wait = Start-Wait "nothing to start ($Reason)" $Seconds @{ notice = $Notice.Pid; app = $Failure.Pid } -Window
    do {
        $children = @($script:Watch.Descendants($Notice.Pid, $Notice.Created))
        if ($children) { Fail "$label`: $Reason, but the notice has started $(($children | ForEach-Object { "$($_.Name) $($_.Pid)" }) -join ', ')" }
        $launchers = @($script:Watch.Since($Failure.Exited, 'gesher-app.exe') | Where-Object { $_.Parent -eq $Notice.Pid })
        if ($launchers) { Fail "$label`: $Reason, but a gesher-app.exe was started by the notice" }
        $lines = @(Get-AppProcessLines (Get-LogSince $Failure.Mark)).Count
        if ($lines -gt $Failure.AppLines) { Fail "$label`: $Reason, but another app process started ($lines app process lines)" }
        Start-Sleep -Milliseconds 100
    } while (-not (Test-WaitOver $wait))
}
function Wait-NoticeEnded($Failure, $Notice, [int] $Seconds, [string] $Reason) {
    $wait = Start-Wait "the notice to end after $Reason" $Seconds @{ notice = $Notice.Pid }
    if (-not [GesherWebViewRestart]::Exited($Notice.Handle, (Get-WaitMilliseconds $wait))) {
        Fail "$($Failure.Label)`: the notice (pid $($Notice.Pid)) did not end $(Get-WaitLimit $wait) of $Reason"
    }
    if (@(Get-NoticeWindows | Where-Object { $_.Pid -eq $Notice.Pid }).Count) { Fail "$($Failure.Label)`: the notice's window outlived its process" }
    [GesherWebViewRestart]::ExitCode($Notice.Handle)
}
function Start-NoticeCase([string] $Label) {
    $failure = Invoke-FailureRun $Label
    $found = Wait-Notice $Label 90 @{ app = $failure.Pid; authority = $failure.Authority }
    $notice = Confirm-AuthorityNotice $failure $found
    # The user has not answered yet: no app child may exist.
    Confirm-NothingStarted $failure $notice 4 'before the user chose'
    [pscustomobject]@{ Failure = $failure; Notice = $notice }
}
function Confirm-NoRestart($Case, [string] $Reason) {
    Confirm-NothingStarted $Case.Failure $Case.Notice 8 $Reason
    $windows = @(Get-NoticeWindows | Where-Object { $_.Pid -eq $Case.Notice.Pid })
    if ($windows.Count) { Fail "$($Case.Failure.Label)`: the notice is still shown after $Reason" }
}

# --- Cases ---------------------------------------------------------------------------------------
function Invoke-CloseCase([string] $Label, [bool] $Escape) {
    $case = Start-NoticeCase $Label
    if ($Escape) {
        # The window's X: WM_CLOSE ends the dialog as IDCANCEL (host_dialog_theme.h).
        if (-not [GesherWebViewRestart]::Post($case.Notice.Window.Handle, $wmClose)) { Fail "$Label`: could not close the notice window" }
        $how = 'the notice window was closed (X)'
    } else {
        if (-not [GesherWebViewRestart]::Click($case.Notice.Window.Handle, $idCancel)) { Fail "$Label`: no Close button" }
        $how = 'Close was chosen'
    }
    Step "$how (notice pid $($case.Notice.Pid))"
    $code = Wait-NoticeEnded $case.Failure $case.Notice 30 $how
    if ($code -ne 0) { Fail "$Label`: the notice exited $code after $how, expected 0" }
    Confirm-NoRestart $case $how
    Pass "an unhandled WebView renderer failure ends the installed protected app with exit 1; the authority's notice appears after it, and when $how nothing starts (no gesher-app.exe, no new app process in 8 s)"
}
function Invoke-UninstallCase {
    $label = 'uninstall'
    $case = Start-NoticeCase $label
    $run = Start-GesherCommand "$label-command" @('uninstall', $package)
    $null = Wait-GesherCommand $run 180
    $null = Wait-NoticeEnded $case.Failure $case.Notice 60 'uninstalling the app'
    Confirm-NoRestart $case 'the app was uninstalled before the user chose'
    Install-Fixture 'uninstall-reinstall'
    # After the reinstall there is no pending restart that fires late.
    $mark = New-LogMark
    $null = Start-Wait 'no app process to start after the uninstall and reinstall' 6 @{ notice = $case.Notice.Pid } -Window
    Start-Sleep -Seconds 6
    if (@(Get-AppProcessLines (Get-LogSince $mark)).Count) { Fail "$label`: an app process started after the uninstall and reinstall" }
    Pass 'uninstalling the failed app before the user chose closes the notice and starts nothing, not even after a reinstall'
}
function Invoke-ShutdownCase {
    $label = 'shutdown'
    $case = Start-NoticeCase $label
    $run = Start-GesherCommand "$label-command" @('shutdown')
    $null = Wait-GesherCommand $run 180
    $wait = Start-Wait "the custom profile's device processes to end" 90 @{ device = @(Get-DevicePids); notice = $case.Notice.Pid }
    while ((Get-DevicePids).Count -and -not (Test-WaitOver $wait)) { Start-Sleep -Milliseconds 500 }
    if ((Get-DevicePids).Count) { Fail "$label`: shutdown left the device running $(Get-WaitLimit $wait): $(Get-DevicePids)" }
    $null = Wait-NoticeEnded $case.Failure $case.Notice 90 'the device was shut down'
    Confirm-NoRestart $case 'the device was shut down before the user chose'
    Pass 'shutting the device down before the user chose ends the notice and starts nothing'
}
function Invoke-RestartCase {
    $label = 'restart'
    $case = Start-NoticeCase $label
    $failure = $case.Failure
    $notice = $case.Notice
    $mark = New-LogMark
    if (-not [GesherWebViewRestart]::Click($notice.Window.Handle, $idYes)) { Fail "$label`: no Restart app button" }
    $clicked = [DateTime]::UtcNow
    Step "Restart app chosen (notice pid $($notice.Pid))"
    # The notice runs the installed gesher-app.exe as its own child: `launch PACKAGE`,
    # the default activity (no --activity), observed while that child lives.
    $pattern = 'app process for ' + [regex]::Escape($package) + ': pid (\d+), start seq (\d+)'
    $wait = Start-Wait 'a new app process after Restart app' 300 @{ notice = $notice.Pid; failed = $failure.Pid }
    $commandLines = [Collections.Generic.List[string]]::new()
    $match = $null
    while ($true) {
        foreach ($child in @($script:Watch.Descendants($notice.Pid, $notice.Created) | Where-Object { $_.Name -ieq 'gesher-app.exe' -and $_.Parent -eq $notice.Pid })) {
            $line = [GesherWebViewRestart]::CommandLine($child.Pid)
            if (-not $line) { $line = "$((Get-CimInstance Win32_Process -Filter "ProcessId=$($child.Pid)" -OperationTimeoutSec $cimSeconds -ErrorAction SilentlyContinue).CommandLine)" }
            if ($line -and -not $commandLines.Contains($line)) { $commandLines.Add($line) }
        }
        $text = Get-LogSince $mark
        $match = [regex]::Match($text, $pattern)
        if ($match.Success) { break }
        if (Test-WaitOver $wait) { Fail "$label`: no new app process $(Get-WaitLimit $wait) of Restart app (launchers seen: $($commandLines -join ' | '))`n$text" }
        Start-Sleep -Milliseconds 100
    }
    $newPid = [int]$match.Groups[1].Value
    Step "new app process $newPid started after Restart app (was $($failure.Pid))"
    if ($newPid -eq $failure.Pid) { Fail "$label`: Restart reused the failed process id $newPid" }
    $newHandle = [GesherWebViewRestart]::Open($newPid)
    $script:Handles.Add($newHandle)
    $authority = Get-Authority -Running
    $newImage = [GesherWebViewRestart]::LongPath([GesherWebViewRestart]::HandleImage($newHandle))
    if ($newImage -ine [GesherWebViewRestart]::LongPath((Join-Path $authority.Runtime 'dalvikvm.exe'))) { Fail "$label`: new app process $newPid is '$newImage', not the protected runtime's" }
    if (([GesherWebViewRestart]::Times($newHandle))[0] -le $failure.Exited) { Fail "$label`: the new process $newPid started before the failed one ended" }
    $children = @($script:Watch.Descendants($notice.Pid, $notice.Created))
    $launchers = @($children | Where-Object { $_.Name -ieq 'gesher-app.exe' -and $_.Parent -eq $notice.Pid })
    if (-not @($launchers | Where-Object { $_.Image -and [GesherWebViewRestart]::LongPath($_.Image) -ieq $appImage }).Count) {
        Fail "$label`: Restart did not run the installed gesher-app.exe ($appImage) as the notice's child: $(($children | ForEach-Object { "$($_.Name) $($_.Pid) [$($_.Image)]" }) -join ', ')"
    }
    foreach ($line in $commandLines) {
        if ($line -notmatch '^"?[^"]+?gesher-app\.exe"?\s+launch\s+com\.gesher\.webapp\s*$') {
            Fail "$label`: the restart's gesher-app.exe was not the ordinary `launch $package`: $line"
        }
    }
    if (-not $commandLines.Count) { Fail "$label`: the restart's gesher-app.exe command line was not observed" }
    # The ordinary application lifecycle: the default WebActivity resumes and shows its window.
    $wait = Start-Wait 'the restarted default Activity to resume and draw its window' 240 @{ app = $newPid; notice = $notice.Pid }
    $window = $null
    while ($true) {
        $text = Get-LogSince $mark
        $frame = [regex]::Match($text.Substring($match.Index), 'first frame drawn \(\d+ presented\), shown, hwnd 0x([0-9a-f]+)')
        if ($frame.Success -and $text.Contains($restartActivityMarker)) {
            $window = [IntPtr][Convert]::ToInt64($frame.Groups[1].Value, 16)
            break
        }
        if ([GesherWebViewRestart]::Exited($newHandle, 0)) { Fail "$label`: the restarted app $newPid ended before it resumed`n$text" }
        if (Test-WaitOver $wait) { Fail "$label`: the restarted app did not resume and draw $(Get-WaitLimit $wait)`n$text" }
        Start-Sleep -Milliseconds 200
    }
    $owner = ([GesherWebViewRestart]::TopWindows() | Where-Object { $_.Handle -eq $window } | Select-Object -First 1)
    if (-not $owner -or $owner.Pid -ne $newPid -or -not $owner.Visible) { Fail "$label`: the restarted app's window 0x$($window.ToString('x')) is not a visible window of process $newPid" }
    $text = Get-LogSince $mark
    if ($text.Contains('ProcessFailureActivity') -or $text.Contains($crashMarker) -or $text.Contains($callbackMarker)) {
        Fail "$label`: the restart ran the failure fixture again (a crash loop), not the app's ordinary launcher activity`n$text"
    }
    if (@(Get-AppProcessLines $text).Count -ne 1) { Fail "$label`: more than one new app process started: $text" }
    # The same custom profile, not the default one.
    $customList = Join-Path $customRealm 'data\system\packages.list'
    if (-not (Test-Path -LiteralPath $customList) -or -not (Select-String -LiteralPath $customList -Pattern ('^' + [regex]::Escape($package) + "`t") -Quiet)) {
        Fail "$label`: $package is not installed in the custom profile's realm $customRealm"
    }
    $defaultList = Join-Path $defaultRealm 'data\system\packages.list'
    if ((Test-Path -LiteralPath $defaultList) -and (Select-String -LiteralPath $defaultList -Pattern ('^' + [regex]::Escape($package) + "`t") -Quiet)) {
        Fail "$label`: $package appeared in the default profile's realm: the restart left the custom profile"
    }
    # The restarted app is stable (no crash loop) and no second notice appears.
    $null = Start-Wait 'the restarted app to keep running (no crash loop)' 12 @{ app = $newPid; window = '0x' + $window.ToString('x') } -Window
    if ([GesherWebViewRestart]::Exited($newHandle, 12000)) {
        Fail "$label`: the restarted app $newPid ended within 12 s (exit $([GesherWebViewRestart]::ExitCode($newHandle)))`n$(Get-LogSince $mark)"
    }
    if (@(Get-NoticeWindows | Where-Object { (Get-NoticeText @([GesherWebViewRestart]::Controls($_.Handle))).Contains($package) }).Count) {
        Fail "$label`: another failure notice appeared after the restart"
    }
    $noticeExit = $null
    $wait = Start-Wait 'the notice and its launcher to end once the app window is up' 300 @{ notice = $notice.Pid; app = $newPid }
    if ([GesherWebViewRestart]::Exited($notice.Handle, (Get-WaitMilliseconds $wait))) { $noticeExit = [GesherWebViewRestart]::ExitCode($notice.Handle) }
    if ($noticeExit -ne 0) { Fail "$label`: the notice/launcher did not end with exit 0 $(Get-WaitLimit $wait) once the app's window was up (exit: $noticeExit)" }
    $script:Summary['restart']['restart'] = [ordered]@{ newPid = $newPid; failedPid = $failure.Pid; window = '0x' + $window.ToString('x')
        launchers = @($launchers | ForEach-Object { "$($_.Name) $($_.Pid) <- $($_.Parent)" }); commandLines = @($commandLines)
        noticeExit = $noticeExit; consentToLaunchSeconds = [int]([DateTime]::UtcNow - $clicked).TotalSeconds }
    # Close the restarted app through its own window, as a user does.
    [void][GesherWebViewRestart]::Post($window, $wmClose)
    # Not a check: the cleanup's uninstall ends it otherwise. Never past the deadline.
    $closeWait = [int][Math]::Min(60000, [Math]::Max(0, ($script:Deadline - [DateTime]::UtcNow).TotalMilliseconds))
    Step "closed the restarted app's window 0x$($window.ToString('x')); waiting up to $([int]($closeWait / 1000)) s for app $newPid to end"
    if (-not [GesherWebViewRestart]::Exited($newHandle, $closeWait)) { Step "$label`: the restarted app did not end after its window was closed; the uninstall below ends it" }
    Pass "Restart app (explicit consent) runs the installed gesher-app.exe 'launch $package' as the notice's child in the same custom profile: new app pid $newPid (was $($failure.Pid)), the default activity resumed with its window, no crash loop and no second notice"
}

# --- Run -------------------------------------------------------------------------------------
# EVIDENCE/case-NAME.json: written as "running" when the case starts, then with its
# outcome, timing, error and the processes it observed when it ends, so that each
# finished case is on disk at once and a case that never ends is still named.
function Write-CaseEvidence($Record) {
    try { Write-Evidence "case-$($Record.case).json" ($Record | ConvertTo-Json -Depth 8) }
    catch { Write-Host "INFO  webview restart: case evidence for $($Record.case) not written: $_" }
}
$script:CasesStarted = [Collections.Generic.List[string]]::new()
function Invoke-Case([string] $Name, [scriptblock] $Body) {
    $script:Phase = $Name
    $script:CasesStarted.Add($Name)
    $started = [DateTime]::UtcNow
    $record = [ordered]@{ case = $Name; status = 'running'; started = $started.ToString('o')
        deadline = $script:Deadline.ToString('o'); profile = $customProfile }
    Write-CaseEvidence $record
    try {
        $authorityPid = try { (Get-Authority).ProcessId } catch { 'unknown' }
        Step "case $Name starts (the gate's deadline $(Format-Utc $script:Deadline), $([int]($script:Deadline - $started).TotalSeconds) s left; authority pid $authorityPid)"
        & $Body
        $record.status = 'passed'
    } catch {
        $record.status = 'failed'
        $record.error = $_.Exception.Message
        # The app's whole log as it is now, whatever the case had reached.
        try { Write-Evidence "case-$Name-failure-app.log" (Get-AppLog).Text } catch { }
        throw
    } finally {
        $ended = [DateTime]::UtcNow
        $record.ended = $ended.ToString('o')
        $record.seconds = [Math]::Round(($ended - $started).TotalSeconds, 1)
        if ($script:Summary.Contains($Name)) { $record.observed = $script:Summary[$Name] }
        Write-CaseEvidence $record
        Step "case $Name $($record.status) after $($record.seconds) s"
    }
}

$problem = $null
$cleanup = [Collections.Generic.List[string]]::new()
$script:Watch = [GesherWebViewRestart+Watch]::new()
try {
    Step "custom profile $customProfile (private realm $customRealm); authority and runtime: $((Get-Authority).Image); cases $($Cases -join ', '); deadline $(Format-Utc $script:Deadline) (-TimeoutMinutes $TimeoutMinutes), then up to $CleanupMinutes min of cleanup"
    Invoke-Case 'install' { Install-Fixture 'install' }
    foreach ($case in $Cases) {
        switch ($case) {
            'close' { Invoke-Case 'close' { Invoke-CloseCase 'close' $false } }
            'close-window' { Invoke-Case 'close-window' { Invoke-CloseCase 'close-window' $true } }
            'uninstall' { Invoke-Case 'uninstall' { Invoke-UninstallCase } }
            'shutdown' { Invoke-Case 'shutdown' { Invoke-ShutdownCase } }
            'restart' { Invoke-Case 'restart' { Invoke-RestartCase } }
        }
    }
} catch {
    $problem = $_
    Write-Host "FAIL  webview restart: $($_.Exception.Message)"
    try { Write-GesherPrivateOperatorFailureForTest $customProfile } catch { Write-Host "No operator evidence: $_" }
} finally {
    # A case the gate never reached is named too: case-NAME.json with "not-run".
    foreach ($name in @('install') + @($Cases)) {
        if (-not $script:CasesStarted.Contains($name)) {
            Write-CaseEvidence ([ordered]@{ case = $name; status = 'not-run'; deadline = $script:Deadline.ToString('o'); profile = $customProfile
                reason = $(if ($problem) { "the gate stopped before this case: $($problem.Exception.Message)" } else { 'the gate stopped before this case' }) })
        }
    }
    # The cleanup has its own deadline, so a failure at the gate's deadline still cleans up,
    # and a cleanup that hangs still ends.
    $script:Phase = 'cleanup'
    $script:Deadline = [DateTime]::UtcNow.AddMinutes($CleanupMinutes)
    $script:DeadlineSource = "-CleanupMinutes $CleanupMinutes"
    $devicePids = try { @(Get-DevicePids) -join ', ' } catch { "unknown ($_)" }
    Step "cleanup starts (its deadline $(Format-Utc $script:Deadline)); device pids $devicePids"
    # Every dialog, app and the device are ended through the ordinary CLI and the dialogs'
    # own Close; only an exact notice of this gate that ignores that is terminated.
    try {
        foreach ($window in @(Get-NoticeWindows)) {
            if ((Get-NoticeText @([GesherWebViewRestart]::Controls($window.Handle))).Contains($package)) { [void][GesherWebViewRestart]::Post($window.Handle, $wmClose) }
        }
    } catch { $cleanup.Add("closing notices: $_") }
    foreach ($command in @('uninstall', $package), @('shutdown')) {
        try {
            $run = Start-GesherCommand "cleanup-$($command[0])" $command
            $null = Wait-GesherCommand $run 180
        } catch { $cleanup.Add("cleanup $($command[0]): $_") }
    }
    try {
        $wait = Start-Wait "the custom profile's device processes to end" 90 @{ device = @(Get-DevicePids) }
        while ((Get-DevicePids).Count -and -not (Test-WaitOver $wait)) { Start-Sleep -Milliseconds 500 }
        if ((Get-DevicePids).Count) { $cleanup.Add("the custom profile device is still running: $(@(Get-DevicePids) -join ', ')") }
    } catch { $cleanup.Add("waiting for the device: $_") }
    # A command of this gate still running now (such as a failure run's own launch) is ended.
    # One that Wait-GesherCommand already ended (and reported) is not reported again.
    foreach ($run in $script:Runs) {
        try {
            if ($run.Ended -or $run.Process.HasExited) { continue }
            $stopped = Stop-GesherCommand $run
            if ($stopped -like 'it had already ended*') { continue }
            $cleanup.Add($(if ($stopped -eq 'it was ended') { "ended lingering $($run.Label) (cmd pid $($run.Process.Id))" }
                else { "lingering $($run.Label) (cmd pid $($run.Process.Id)): $stopped" }))
        } catch { $cleanup.Add("lingering $($run.Label): $_") }
    }
    try {
        foreach ($notice in $script:Notices) {
            $handle = $null
            try { $handle = [GesherWebViewRestart]::Open($notice.Pid) } catch { continue }
            try {
                # Past the cleanup deadline a stuck notice is still ended, without waiting.
                $grace = [int][Math]::Min(15000, [Math]::Max(0, ($script:Deadline - [DateTime]::UtcNow).TotalMilliseconds))
                Step "waiting up to $([int]($grace / 1000)) s for this gate's notice $($notice.Pid) to end before ending it"
                if (([GesherWebViewRestart]::Times($handle))[0] -eq $notice.Created -and -not [GesherWebViewRestart]::Exited($handle, $grace)) {
                    if ([GesherWebViewRestart]::TerminateExact($notice.Pid, $notice.Created)) { $cleanup.Add("terminated stuck notice $($notice.Pid)") }
                }
            } finally { [GesherWebViewRestart]::Close($handle) }
        }
    } catch { $cleanup.Add("ending notices: $_") }
    try {
        $logs = Join-Path $customRealm 'logs'
        if (Test-Path -LiteralPath $logs -PathType Container) {
            Copy-Item -LiteralPath $logs -Destination (Join-Path $evidence 'custom-realm-logs') -Recurse -Force
        }
        ($script:Summary | ConvertTo-Json -Depth 8) | Set-Content -LiteralPath (Join-Path $evidence 'summary.json') -Encoding utf8
    } catch { $cleanup.Add("evidence: $_") }
    foreach ($handle in $script:Handles) { [GesherWebViewRestart]::Close($handle) }
    if ($script:Watch) { $script:Watch.Dispose() }
    # The profile directory is this gate's own temporary folder; the private realm is the
    # service's and is retired with the installation.
    try { Remove-Item -LiteralPath $customProfile -Recurse -Force -ErrorAction Stop } catch { Write-Host "INFO  webview restart: the temporary profile folder was not removed: $_" }
    Step "cleanup ended$(if ($cleanup.Count) { " with problems: $($cleanup -join '; ')" })"
}
if ($problem) { throw $problem }
if ($cleanup.Count) { Fail "cleanup problems: $($cleanup -join '; ')" }
