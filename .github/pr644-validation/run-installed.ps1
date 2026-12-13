# Diagnostic validation branch only. Run the unchanged installed isolation test.
[CmdletBinding()]
param(
    [string] $SetupPath = '',
    [string] $EvidenceRoot = (Join-Path $PSScriptRoot '../../out')
)
$ErrorActionPreference = 'Stop'
$repository = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../..'))
$EvidenceRoot = [IO.Path]::GetFullPath($EvidenceRoot)
$isolationEvidence = Join-Path $EvidenceRoot 'installed-isolation'
$deviceEvidence = Join-Path $EvidenceRoot 'installed-private-device'
$bootstrapEvidence = Join-Path $EvidenceRoot 'installed-bootstrap'
foreach ($directory in $isolationEvidence, $deviceEvidence, $bootstrapEvidence) {
    New-Item -ItemType Directory -Force -Path $directory | Out-Null
}
$app = Join-Path $env:LOCALAPPDATA 'Programs\Gesher'
$installLog = Join-Path $env:RUNNER_TEMP 'gesher-standard-install.log'
$uninstallLog = Join-Path $EvidenceRoot 'gesher-standard-uninstall.log'
$uiLog = Join-Path $bootstrapEvidence 'uiapp-launch.log'
$uiProcess = $null
$uiWindow = [IntPtr]::Zero
$uiWindowVerified = $false
$installAttempted = $false
$failure = $null
$cleanupFailure = $null
$script:evidenceErrors = [Collections.Generic.List[string]]::new()
$environment = @{
    GESHER_SANDBOX = 'appcontainer-trusted'
    GESHER_LOCALES = 'en-US'
    GESHER_REQUIRE_BOOT_IMAGE = '1'
    GESHER_LOG_EXECUTION = '1'
    GESHER_APP_WINDOW = 'headless'
    GESHER_PROFILE = $null
}
$previousEnvironment = @{}
foreach ($name in $environment.Keys) {
    $previousEnvironment[$name] = [Environment]::GetEnvironmentVariable($name, 'Process')
    [Environment]::SetEnvironmentVariable($name, $environment[$name], 'Process')
}

function Copy-ValidationEvidence([string] $Source, [string] $Destination, [switch] $Recurse) {
    try {
        if (Test-Path -LiteralPath $Source) {
            Copy-Item -LiteralPath $Source -Destination $Destination -Recurse:$Recurse -Force
        }
    } catch {
        $message = "Could not preserve ${Source}: $($_.Exception.Message)"
        $script:evidenceErrors.Add($message)
        Write-Warning $message
    }
}

function Save-ValidationEvidence {
    # Copy before uninstall: that normal operation removes the private realm.
    Copy-ValidationEvidence (Join-Path $script:PrivateRealm 'logs') $deviceEvidence -Recurse
    Copy-ValidationEvidence (Join-Path $script:PrivateRealm 'data/system/native-resource-broker.log') $deviceEvidence
    Copy-ValidationEvidence (Join-Path $script:PrivateRealm 'data/system/gesher-device') $deviceEvidence
    Copy-ValidationEvidence $installLog $deviceEvidence
    $serviceDirectory = Join-Path $env:ProgramFiles 'Gesher Raw USB Broker'
    $serviceEvidence = Join-Path $deviceEvidence 'service'
    New-Item -ItemType Directory -Force -Path $serviceEvidence | Out-Null
    foreach ($log in @(Get-ChildItem -LiteralPath $serviceDirectory -File -Filter '*.log*' -ErrorAction SilentlyContinue)) {
        Copy-ValidationEvidence $log.FullName $serviceEvidence
    }
    Copy-ValidationEvidence (Join-Path $serviceDirectory 'protected-startup.log') $deviceEvidence
    # The unchanged test writes approved-launch.log and restored-launch.log in
    # installed-isolation. Keep the complete append-only app log alongside them.
    try {
        Get-PrivateAppLog 'com.gesher.uiapp' |
            Set-Content -LiteralPath (Join-Path $isolationEvidence 'uiapp-lifecycle.log') -Encoding utf8NoBOM
    } catch {
        $script:evidenceErrors.Add("Could not preserve uiapp lifecycle: $($_.Exception.Message)")
    }
}

Push-Location $repository
try {
    . tests/windows/shell/InstalledPrivateDeviceHelpers.ps1
    . tests/windows/graphics/WindowChecks.ps1
    $script:PrivateRealm = Get-GesherPrivateRealmForTest ''
    if (Test-Path -LiteralPath (Join-Path $app 'unins000.exe')) {
        throw 'The validation job requires a fresh runner without an existing standard Gesher installation.'
    }
    if (-not $SetupPath) {
        $setups = @(Get-ChildItem -Path 'installer/gesher-setup-*.exe' -File)
        if ($setups.Count -ne 1) { throw "Expected one newly built standard installer, found $($setups.Count)." }
        $SetupPath = $setups[0].FullName
    }
    $SetupPath = (Get-Item -LiteralPath $SetupPath -ErrorAction Stop).FullName
    $fixture = Join-Path $repository 'dist/uiapp.apk'
    if (-not (Test-Path -LiteralPath $fixture -PathType Leaf)) { throw "Missing signed UI fixture: $fixture" }
    $installAttempted = $true
    $installation = Start-Process $SetupPath -ArgumentList '/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART', "/LOG=`"$installLog`"" -Wait -PassThru
    try {
        if ($installation.ExitCode -ne 0) {
            Get-Content -LiteralPath $installLog -Tail 100 -ErrorAction SilentlyContinue | Out-Host
            throw "Standard installer failed with exit $($installation.ExitCode); full log: $installLog"
        }
    } finally { $installation.Dispose() }
    foreach ($file in 'gesher-launch.exe', 'gesher-app.cmd', 'unins000.exe') {
        if (-not (Test-Path -LiteralPath (Join-Path $app $file) -PathType Leaf)) {
            throw "Successful standard installer did not publish $file; full log: $installLog"
        }
    }

    # Same installed APK entry point and cold-start bound as ci.yml. Limit this
    # bootstrap to a current process's real frame and its normal close lifecycle.
    $uiapp = Join-Path $env:TEMP 'uiapp.apk'
    Copy-Item -LiteralPath $fixture -Destination $uiapp -Force
    $pattern = 'app process for com\.gesher\.uiapp: pid (\d+), start seq (\d+)'
    $before = [regex]::Matches("$(Get-PrivateAppLog 'com.gesher.uiapp')", $pattern) | Select-Object -Last 1
    $previousSequence = if ($null -ne $before -and $before.Success) { $before.Groups[2].Value } else { '' }
    $start = [Diagnostics.ProcessStartInfo]::new('cmd.exe', "/d /s /c `"`"$app\gesher-app.cmd`" `"$uiapp`" --hidden-window > `"$uiLog`" 2>&1`"")
    $start.UseShellExecute = $false
    $start.CreateNoWindow = $true
    $uiProcess = [Diagnostics.Process]::Start($start)
    $deadline = [DateTime]::UtcNow.AddSeconds(400)
    while ([DateTime]::UtcNow -lt $deadline -and -not $uiProcess.HasExited) {
        $text = "$(Get-PrivateAppLog 'com.gesher.uiapp')"
        $started = [regex]::Matches($text, $pattern) | Select-Object -Last 1
        if ($null -ne $started -and $started.Success -and $started.Groups[2].Value -ne $previousSequence) {
            $frame = [regex]::Matches($text.Substring($started.Index), 'first frame drawn \(\d+ presented\), \w+, hwnd 0x([0-9a-f]+)') | Select-Object -Last 1
            if ($null -ne $frame -and $frame.Success) {
                $uiWindow = [IntPtr][Convert]::ToInt64($frame.Groups[1].Value, 16)
                $owner = [GesherWin32]::ProcessId($uiWindow)
                if ($owner -ne [int]$started.Groups[1].Value) { throw 'The bootstrap frame does not belong to the current UI app process.' }
                $uiWindowVerified = $true
                break
            }
        }
        Start-Sleep -Milliseconds 250
    }
    if (-not $uiWindowVerified) { throw "Installed uiapp.apk did not present its first frame. See $uiLog" }
    if (-not [GesherWin32]::PostMessageW($uiWindow, 0x0010, [IntPtr]::Zero, [IntPtr]::Zero)) {
        throw 'Could not close the verified bootstrap UI window.'
    }
    if (-not $uiProcess.WaitForExit(120000)) { throw 'The bootstrap app did not end within 120s after WM_CLOSE.' }
    if ($uiProcess.ExitCode -ne 0) { throw "The bootstrap launch exited with $($uiProcess.ExitCode)." }
    $text = Get-InstalledUiLog
    $text | Set-Content -LiteralPath (Join-Path $bootstrapEvidence 'uiapp-complete.log') -Encoding utf8NoBOM
    foreach ($wanted in 'UiActivity onDestroy', "launched`tcom.gesher.uiapp") {
        if (-not "$text".Contains($wanted)) { throw "The bootstrap app did not report '$wanted'." }
    }
    Write-Host 'PASS: installed UI fixture presented a frame and completed its normal close lifecycle.'

    & tests/windows/shell/InstalledAppIsolationChecks.ps1 -RuntimeDirectory $app -EvidenceDirectory $isolationEvidence
} catch {
    $failure = $_
    Write-Host "Installed isolation validation failed: $($_.Exception.Message)"
} finally {
    if ($uiProcess) {
        try {
            if (-not $uiProcess.HasExited) {
                if ($uiWindowVerified) { [void][GesherWin32]::PostMessageW($uiWindow, 0x0010, [IntPtr]::Zero, [IntPtr]::Zero) }
                if (-not $uiProcess.WaitForExit(5000)) { $uiProcess.Kill($true); [void]$uiProcess.WaitForExit(5000) }
            }
        } catch {
            if (-not $cleanupFailure) { $cleanupFailure = $_ }
            Write-Warning "Bootstrap launcher cleanup failed: $($_.Exception.Message)"
        } finally { $uiProcess.Dispose() }
    }
    try { Save-ValidationEvidence }
    catch {
        if (-not $cleanupFailure) { $cleanupFailure = $_ }
        Write-Warning "Evidence collection failed: $($_.Exception.Message)"
    }
    $uninstaller = Join-Path $app 'unins000.exe'
    if ($installAttempted -and (Test-Path -LiteralPath $uninstaller -PathType Leaf)) {
        try {
            $uninstall = Start-Process $uninstaller -ArgumentList '/VERYSILENT', '/SUPPRESSMSGBOXES', "/LOG=`"$uninstallLog`"" -Wait -PassThru
            try {
                if ($uninstall.ExitCode -ne 0) { throw "Standard uninstaller exited with $($uninstall.ExitCode)." }
            } finally { $uninstall.Dispose() }
            # The normal uninstaller can hand over to a copy of itself.
            $deadline = [DateTime]::UtcNow.AddSeconds(60)
            while ((Test-Path -LiteralPath $uninstaller) -and [DateTime]::UtcNow -lt $deadline) { Start-Sleep -Seconds 1 }
            if (Test-Path -LiteralPath $uninstaller) { throw 'The standard uninstaller did not finish within 60s.' }
        } catch {
            if (-not $cleanupFailure) { $cleanupFailure = $_ }
            Write-Warning "Standard uninstall failed: $($_.Exception.Message)"
        }
    }
    foreach ($name in $previousEnvironment.Keys) {
        [Environment]::SetEnvironmentVariable($name, $previousEnvironment[$name], 'Process')
    }
    Pop-Location
}
# A later evidence/cleanup failure must not replace the actual isolation failure.
if ($failure) { throw $failure }
if ($cleanupFailure) { throw $cleanupFailure }
if ($script:evidenceErrors.Count) { throw ($script:evidenceErrors -join [Environment]::NewLine) }
