#requires -Version 7.0
<#
Observes the existing altstack overflow fixtures from tracks 21 and 42.
Run after the workflow validates and assembles the current-run artifacts.
No fixture, runtime, stack size, exception disposition, or assertion is changed.

CDB launches each fixture once. First-chance AV/stack-overflow exceptions go to
the application's handlers; only an unhandled second-chance exception collects
registers, the exception record, TEB, module addresses, and bounded stack traces.
There is no dump, environment inspection, automatic symbol download, or retry.

References for the debugger options and second-chance command:
https://learn.microsoft.com/en-us/windows-hardware/drivers/debugger/cdb-command-line-options
https://learn.microsoft.com/en-us/windows-hardware/drivers/debuggercmds/sx--sxd--sxe--sxi--sxn--sxr--sx---set-exceptions-
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string] $Dir,
    [Parameter(Mandatory)][string] $EvidenceDirectory,
    [ValidatePattern('^[0-9a-f]{40}$')]
    [string] $ExpectedSourceSha = '1eca17f28418b420f9e667bfc1bead8418395723',
    [ValidateRange(10, 120)][int] $TimeoutSeconds = 75,
    [ValidateRange(30, 300)][int] $OverallTimeoutSeconds = 180
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$overall = [Diagnostics.Stopwatch]::StartNew()
$repo = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../..'))
$evidence = [IO.Path]::GetFullPath($EvidenceDirectory)
$evidenceReady = $false
$manifest = [ordered]@{
    schema = 1
    purpose = 'PR 642: observe existing native altstack overflow failures'
    expected_source_sha = $ExpectedSourceSha
    started_utc = [DateTime]::UtcNow.ToString('O')
    per_process_timeout_seconds = $TimeoutSeconds
    overall_timeout_seconds = $OverallTimeoutSeconds
    fixture_attempts = 1
    first_chance = 'Application handlers receive AV and stack-overflow exceptions normally'
    second_chance = 'Exception record, registers, TEB, modules, current/all-thread stacks; no dump'
    result = 'initializing'
    runs = @()
}

function Write-Manifest {
    $manifest.elapsed_ms = [long]$overall.ElapsedMilliseconds
    $manifest | ConvertTo-Json -Depth 8 |
        Set-Content -LiteralPath (Join-Path $evidence 'manifest.json') -Encoding utf8NoBOM
}

function File-Record([string] $Path, [string] $Name) {
    $file = Get-Item -LiteralPath $Path
    if ($file.PSIsContainer) { throw "Expected a file: $Name" }
    [ordered]@{
        name = $Name
        bytes = $file.Length
        sha256 = (Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
    }
}

function Remaining-WaitMilliseconds([int] $Maximum) {
    [int][Math]::Max(0, [Math]::Min($Maximum,
        $OverallTimeoutSeconds * 1000 - $overall.ElapsedMilliseconds))
}

function Invoke-ObservedFixture([string] $Name, [string] $Executable, [string[]] $Arguments) {
    # Reserve time for terminating the debugger/child and draining redirected
    # handles, rather than starting a fixture after the overall budget is gone.
    $remaining = [Math]::Floor($OverallTimeoutSeconds - $overall.Elapsed.TotalSeconds - 10)
    $budget = [int][Math]::Min($TimeoutSeconds, $remaining)
    $record = [ordered]@{
        name = $Name
        executable = $Executable
        arguments = $Arguments
        working_directory = $repo
        status = 'not-started'
        timeout_seconds = $budget
        debugger_exit_code = $null
        second_chance = $false
        second_chance_capture_complete = $false
        debugger_configured = $false
        output_complete = $false
        fixture_header_seen = $false
        fixture_success_seen = $false
        elapsed_ms = 0
    }
    if ($budget -lt 1) {
        $record.status = 'overall-timeout-before-launch'
        return $record
    }

    $watch = [Diagnostics.Stopwatch]::StartNew()
    $stdoutTask = $null
    $stderrTask = $null
    $started = $false
    $process = [Diagnostics.Process]::new()
    try {
        $psi = [Diagnostics.ProcessStartInfo]::new()
        $psi.FileName = $script:cdb
        $psi.WorkingDirectory = $repo
        $psi.UseShellExecute = $false
        $psi.CreateNoWindow = $true
        $psi.RedirectStandardInput = $true
        $psi.RedirectStandardOutput = $true
        $psi.RedirectStandardError = $true
        # -hd preserves the ordinary heap. -cf installs the filters before g;
        # -G exits on normal target termination. No -pd: quitting or killing the
        # debugger must terminate its target, not leave the fixture behind.
        foreach ($arg in @('-G', '-hd', '-noshell', '-nosqm', '-sins',
                            '-y', $script:symbolDirectory, '-cf', $script:commandFile,
                            $Executable) + $Arguments) {
            $psi.ArgumentList.Add($arg)
        }
        $process.StartInfo = $psi
        if (-not $process.Start()) { throw 'CDB did not start' }
        $started = $true
        $record.debugger_pid = $process.Id
        $stdoutTask = $process.StandardOutput.ReadToEndAsync()
        $stderrTask = $process.StandardError.ReadToEndAsync()
        $process.StandardInput.Close()
        $record.status = 'running'
        while (-not $process.WaitForExit(100)) {
            if ($watch.Elapsed.TotalSeconds -ge $budget -or
                $overall.Elapsed.TotalSeconds -ge ($OverallTimeoutSeconds - 10)) {
                $record.status = 'timed-out'
                $process.Kill($true)
                break
            }
        }
        if (-not $process.WaitForExit((Remaining-WaitMilliseconds 5000))) {
            $record.status = 'cleanup-failed'
        } else {
            $record.debugger_exit_code = $process.ExitCode
        }
        $readers = [Threading.Tasks.Task[]]@($stdoutTask, $stderrTask)
        $record.output_complete = [Threading.Tasks.Task]::WaitAll($readers, (Remaining-WaitMilliseconds 5000))
        $stdout = if ($stdoutTask.IsCompletedSuccessfully) { $stdoutTask.Result } else { '' }
        $stderr = if ($stderrTask.IsCompletedSuccessfully) { $stderrTask.Result } else { '' }
        $stdout | Set-Content -LiteralPath (Join-Path $evidence "$Name.stdout.txt") -Encoding utf8NoBOM
        $stderr | Set-Content -LiteralPath (Join-Path $evidence "$Name.stderr.txt") -Encoding utf8NoBOM
        $text = $stdout + "`n" + $stderr
        # Match emitted markers, not a debugger command echo that mentions one.
        $record.second_chance = $text -match '(?m)^PR642_SECOND_CHANCE\r?$'
        $record.second_chance_capture_complete = $text -match '(?m)^PR642_SECOND_CHANCE_END\r?$'
        $record.debugger_configured = $text -match '(?m)^PR642_DEBUGGER_CONFIGURED\r?$'
        $record.fixture_header_seen = $text -match '(?m)^altstack contract: overflow\r?$'
        $record.fixture_success_seen = $text -match '(?m)^altstack contract: 0 failures\r?$'
        if ($record.status -eq 'running') {
            if (-not $record.output_complete) {
                $record.status = 'incomplete-output'
            } elseif ($record.second_chance) {
                $record.status = 'second-chance-exception'
            } elseif ($record.debugger_exit_code -eq 0 -and $record.debugger_configured -and
                      $record.fixture_header_seen -and $record.fixture_success_seen) {
                $record.status = 'fixture-passed-under-debugger'
            } else {
                $record.status = 'fixture-or-debugger-failed'
            }
        }
    } catch {
        $record.status = 'diagnostic-error'
        $record.error = $_.Exception.Message
    } finally {
        # Kill only this owned process tree. CDB's normal debuggee-on-exit
        # behavior also covers a target whose parent has already exited.
        try {
            if ($started -and -not $process.HasExited) {
                $process.Kill($true)
                if (-not $process.WaitForExit((Remaining-WaitMilliseconds 5000))) { $record.status = 'cleanup-failed' }
            }
        } catch {
            $record.status = 'cleanup-failed'
            $record.cleanup_error = $_.Exception.Message
        }
        $process.Dispose()
        $record.elapsed_ms = [long]$watch.ElapsedMilliseconds
    }
    return $record
}

try {
    if (Test-Path -LiteralPath $evidence) {
        if (@(Get-ChildItem -LiteralPath $evidence -Force).Count -ne 0) {
            throw 'EvidenceDirectory must be empty, to avoid mixing observations from different runs'
        }
    } else {
        New-Item -ItemType Directory -Path $evidence | Out-Null
    }
    $evidenceReady = $true
    if (-not $IsWindows) { throw 'Native diagnostics require Windows and PowerShell 7' }
    $dist = (Resolve-Path -LiteralPath $Dir).Path
    # NoDrive is exactly the transform used by run-tests.ps1/track 42.
    $guest = ((Join-Path $dist 'altstack-x86_64') -replace '\\', '/') -replace '^[A-Za-z]:', ''
    if ([IO.Path]::GetPathRoot($dist) -ine [IO.Path]::GetPathRoot($repo)) {
        throw 'The assembled dist and checkout must be on the same drive for track 42 NoDrive paths'
    }
    $source = (& git -C $repo rev-parse HEAD | Out-String).Trim()
    if ($LASTEXITCODE -ne 0 -or $source -cne $ExpectedSourceSha) {
        throw "Source checkout does not match expected $ExpectedSourceSha (observed: $source)"
    }
    $manifest.checkout_sha = $source
    $manifest.source_files = @(
        foreach ($relative in @('tests/exec/altstack_contract.c',
                'tests/windows/tracks/21-posix.ps1', 'tests/windows/tracks/42-exec.ps1',
                'compat/posix/src/fault_signals.cc', 'compat/posix/src/signal.cc',
                'compat/bionic/signal_bionic.cc', 'compat/elf/tls.cc')) {
            File-Record (Join-Path $repo $relative) $relative
        }
    )
    $manifest.diagnostic_script = File-Record $PSCommandPath 'Invoke-Pr642NativeDiagnostics.ps1'
    $manifest.inputs = @(
        foreach ($relative in @('altstack_contract_test.exe', 'gesher-exec.exe', 'altstack-x86_64')) {
            File-Record (Join-Path $dist $relative) $relative
        }
    )
    if (-not ${env:ProgramFiles(x86)}) {
        throw 'Native diagnostics unavailable: the Windows SDK installation root is absent'
    }
    $script:cdb = Join-Path ${env:ProgramFiles(x86)} 'Windows Kits/10/Debuggers/x64/cdb.exe'
    if (-not (Test-Path -LiteralPath $script:cdb -PathType Leaf)) {
        throw 'Native diagnostics unavailable: the hosted Windows SDK has no x64 cdb.exe'
    }
    $manifest.debugger = File-Record $script:cdb 'Windows SDK x64 cdb.exe'
    $manifest.debugger.file_version = (Get-Item -LiteralPath $script:cdb).VersionInfo.FileVersion
    $script:symbolDirectory = Join-Path $evidence 'local-symbols'
    New-Item -ItemType Directory -Path $script:symbolDirectory | Out-Null
    $script:commandFile = Join-Path $evidence 'second-chance.cdb.txt'
    # The current live-debugging exception thread already supplies the register
    # context; .ecxr is for crash dumps. k omits parameter/local-value dumps.
    $capture = '.echo PR642_SECOND_CHANCE; .lastevent; .exr -1; r; !teb; k 40; ~*k 40; lm; .echo PR642_SECOND_CHANCE_END; q'
    @(
        'sxd *'
        ('sxd -c "" -c2 "' + $capture + '" av')
        ('sxd -c "" -c2 "' + $capture + '" sov')
        '.echo PR642_DEBUGGER_CONFIGURED'
        'g'
    ) | Set-Content -LiteralPath $script:commandFile -Encoding ascii
    $manifest.result = 'running'
    Write-Manifest
    # Exact existing argument vectors from 21-posix.ps1 and 42-exec.ps1.
    $cases = @(
        @{ Name = 'gesher-posix-overflow'; Executable = (Join-Path $dist 'altstack_contract_test.exe'); Arguments = @('overflow') }
        @{ Name = 'ndk-x86_64-overflow'; Executable = (Join-Path $dist 'gesher-exec.exe'); Arguments = @('--elf', $guest, 'altstack', 'overflow') }
    )
    foreach ($case in $cases) {
        $observation = Invoke-ObservedFixture @case
        $manifest.runs += $observation
        Write-Host "NATIVE_DIAGNOSTIC $($observation.name): $($observation.status) ($($observation.elapsed_ms) ms)"
        Write-Manifest
        if ($observation.status -eq 'cleanup-failed') { break }
    }
    $failed = @($manifest.runs | Where-Object { $_.status -ne 'fixture-passed-under-debugger' })
    $manifest.result = if ($failed.Count -eq 0 -and $manifest.runs.Count -eq 2) { 'passed-under-debugger' } else { 'failed' }
    $manifest.finished_utc = [DateTime]::UtcNow.ToString('O')
    Write-Manifest
    if ($manifest.result -ne 'passed-under-debugger') {
        throw 'Native diagnostics retained a failure or incomplete observation; inspect manifest and transcripts'
    }
} catch {
    if ($manifest.result -ne 'failed') { $manifest.result = 'diagnostic-error' }
    $manifest.error = $_.Exception.Message
    $manifest.finished_utc = [DateTime]::UtcNow.ToString('O')
    if ($evidenceReady) { Write-Manifest }
    throw
}
