# Diagnostic branch only: execute the complete package installed step. Its only
# addition is evidence collection immediately before its ordinary uninstaller.
[CmdletBinding()]
param([string] $EvidenceRoot = (Join-Path $PSScriptRoot '../../out'))
$ErrorActionPreference = 'Stop'
$pr644Repository = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../..'))
$EvidenceRoot = [IO.Path]::GetFullPath($EvidenceRoot)
$script:Pr644ValidationState = @{
    Root = $EvidenceRoot
    Scripts = Join-Path $EvidenceRoot 'pr644-validation/scripts'
    Phases = Join-Path $EvidenceRoot 'pr644-validation/evidence'
    OriginalDeviceEvidence = Join-Path $pr644Repository 'out/installed-private-device'
    App = Join-Path $env:LOCALAPPDATA 'Programs\Gesher'
    Realm = $null
    Collector = $null
    StartedUtc = [DateTime]::UtcNow
    EnteredInstalledStep = $false
    Failure = $null
    CleanupFailure = $null
    EvidenceErrors = [Collections.Generic.List[string]]::new()
    PortableRootsBefore = @()
}
$pr644PreviousEnvironment = @{}
foreach ($pr644Name in 'GESHER_SANDBOX', 'GESHER_LOCALES', 'GESHER_REQUIRE_BOOT_IMAGE',
         'GESHER_LOG_EXECUTION', 'GESHER_APP_WINDOW', 'GESHER_PROFILE') {
    $pr644PreviousEnvironment[$pr644Name] = [Environment]::GetEnvironmentVariable($pr644Name, 'Process')
}

function Copy-Pr644ValidationEvidence([string] $Source, [string] $Destination, [switch] $Recurse) {
    try {
        if (Test-Path -LiteralPath $Source) {
            Copy-Item -LiteralPath $Source -Destination $Destination -Recurse:$Recurse -Force
        }
    } catch {
        $message = "Could not preserve ${Source}: $($_.Exception.Message)"
        $script:Pr644ValidationState.EvidenceErrors.Add($message)
        Write-Warning $message
    }
}

function Save-Pr644ValidationEvidence([string] $Phase) {
    # Evidence must never interrupt the original uninstall or replace a failure.
    try {
        $state = $script:Pr644ValidationState
        $destination = Join-Path $state.Phases $Phase
        New-Item -ItemType Directory -Force -Path $destination | Out-Null
        if ($state.Collector) {
            try { & $state.Collector }
            catch {
                $state.EvidenceErrors.Add("Original private-device collection: $($_.Exception.Message)")
                Write-Warning "Original private-device collection failed: $($_.Exception.Message)"
            }
        }
        foreach ($file in @(Get-ChildItem -LiteralPath $state.OriginalDeviceEvidence -File -ErrorAction SilentlyContinue)) {
            Copy-Pr644ValidationEvidence $file.FullName $destination
        }
        if ($state.Realm) {
            Copy-Pr644ValidationEvidence (Join-Path $state.Realm 'logs') $destination -Recurse
            foreach ($relative in 'data/system/native-resource-broker.log', 'data/system/gesher-device') {
                Copy-Pr644ValidationEvidence (Join-Path $state.Realm $relative) $destination
            }
        }
        Copy-Pr644ValidationEvidence (Join-Path $env:LOCALAPPDATA 'Gesher/public-shell/com.gesher.uiapp') $destination -Recurse
        Copy-Pr644ValidationEvidence (Join-Path $state.Root 'installed-isolation') $destination -Recurse
        Copy-Pr644ValidationEvidence (Join-Path $env:TEMP 'uiapp-launch.log') $destination
        Copy-Pr644ValidationEvidence (Join-Path $env:RUNNER_TEMP 'gesher-standard-install.log') $destination
        $service = Join-Path $env:ProgramFiles 'Gesher Raw USB Broker'
        $serviceEvidence = Join-Path $destination 'service'
        New-Item -ItemType Directory -Force -Path $serviceEvidence | Out-Null
        foreach ($log in @(Get-ChildItem -LiteralPath $service -File -Filter '*.log*' -ErrorAction SilentlyContinue)) {
            Copy-Pr644ValidationEvidence $log.FullName $serviceEvidence
        }
        [ordered]@{ Phase=$Phase; CapturedUtc=[DateTime]::UtcNow.ToString('o'); Realm=$state.Realm } |
            ConvertTo-Json | Set-Content -LiteralPath (Join-Path $destination 'snapshot.json') -Encoding utf8NoBOM
    } catch {
        $script:Pr644ValidationState.EvidenceErrors.Add("Evidence ${Phase}: $($_.Exception.Message)")
        Write-Warning "Evidence collection failed (${Phase}): $($_.Exception.Message)"
    }
}

Push-Location $pr644Repository
try {
    $env:GESHER_SANDBOX = 'appcontainer-trusted'
    $env:GESHER_LOCALES = 'en-US'
    $env:GESHER_PROFILE = $null
    . tests/windows/shell/PrivateRuntimeLogs.ps1
    $script:Pr644ValidationState.Realm = Get-GesherPrivateRealmForTest ''
    if (Test-Path -LiteralPath $script:Pr644ValidationState.App) {
        throw 'The validation job requires a fresh runner without an existing standard Gesher installation.'
    }
    $pr644Setups = @(Get-ChildItem -Path 'installer/gesher-setup-*.exe' -File)
    if ($pr644Setups.Count -ne 1) { throw "Expected one newly built standard installer, found $($pr644Setups.Count)." }
    $script:Pr644ValidationState.PortableRootsBefore = @(
        Get-ChildItem -LiteralPath $env:RUNNER_TEMP -Directory -Filter 'gesher-portable-runtime-*' |
            ForEach-Object FullName
    )
    python "$PSScriptRoot/extract-package-step.py" `
        --step 'Install, run Hello, uninstall' `
        --step 'Collect standard installed private device evidence' `
        --output-directory $script:Pr644ValidationState.Scripts --before-uninstall-evidence
    if ($LASTEXITCODE -ne 0) { throw 'Could not extract the exact original package scripts.' }
    $pr644InstalledScript = Join-Path $script:Pr644ValidationState.Scripts 'install-run-hello-uninstall.ps1'
    $script:Pr644ValidationState.Collector = Join-Path $script:Pr644ValidationState.Scripts 'collect-standard-installed-private-device-evidence.ps1'
    foreach ($pr644Script in $pr644InstalledScript, $script:Pr644ValidationState.Collector) {
        $pr644Tokens = $null
        $pr644ParseErrors = $null
        $null = [Management.Automation.Language.Parser]::ParseFile($pr644Script, [ref]$pr644Tokens, [ref]$pr644ParseErrors)
        if ($pr644ParseErrors.Count) { throw "Extracted PowerShell does not parse: $($pr644ParseErrors -join '; ')" }
    }
    Write-Host 'Executing the complete original package installed step; source and executed scripts are preserved in out/pr644-validation/scripts.'
    $script:Pr644ValidationState.EnteredInstalledStep = $true
    # Dot-source in the same step scope as Actions. All original commands,
    # assertions and limits remain, including portable, upgrade and uninstall.
    . $pr644InstalledScript
    if ($LASTEXITCODE -ne 0) { throw "The original package installed step left native exit code $LASTEXITCODE." }
} catch {
    $script:Pr644ValidationState.Failure = $_
    Write-Host "Complete installed package validation failed: $($_.Exception.Message)"
} finally {
    Save-Pr644ValidationEvidence -Phase 'after-step'
    # The original body records the shell-extension holder it owns. On failure
    # release only that child before the ordinary uninstaller removes the app.
    $pr644Holder = Get-Variable -Name holder -Scope Local -ValueOnly -ErrorAction SilentlyContinue
    if ($pr644Holder -is [Diagnostics.Process]) {
        try {
            if (-not $pr644Holder.HasExited) {
                $pr644Holder.Kill()
                if (-not $pr644Holder.WaitForExit(5000)) { throw 'The owned shell-extension holder did not end within 5s.' }
            }
        } catch {
            $script:Pr644ValidationState.CleanupFailure = $_
            Write-Warning "Owned shell-extension holder cleanup failed: $($_.Exception.Message)"
        } finally { $pr644Holder.Dispose() }
    }
    $pr644Uninstaller = Join-Path $script:Pr644ValidationState.App 'unins000.exe'
    if ($script:Pr644ValidationState.EnteredInstalledStep -and (Test-Path -LiteralPath $pr644Uninstaller -PathType Leaf)) {
        try {
            $pr644UninstallLog = Join-Path $EvidenceRoot 'gesher-standard-uninstall.log'
            $pr644Uninstall = Start-Process $pr644Uninstaller -ArgumentList '/VERYSILENT', '/SUPPRESSMSGBOXES', "/LOG=`"$pr644UninstallLog`"" -Wait -PassThru
            try {
                if ($pr644Uninstall.ExitCode -ne 0) { throw "Standard uninstaller exited with $($pr644Uninstall.ExitCode)." }
            } finally { $pr644Uninstall.Dispose() }
            $pr644Deadline = [DateTime]::UtcNow.AddSeconds(60)
            while ((Test-Path -LiteralPath $pr644Uninstaller) -and [DateTime]::UtcNow -lt $pr644Deadline) { Start-Sleep -Seconds 1 }
            if (Test-Path -LiteralPath $pr644Uninstaller) { throw 'The standard uninstaller did not finish within 60s.' }
        } catch {
            if (-not $script:Pr644ValidationState.CleanupFailure) { $script:Pr644ValidationState.CleanupFailure = $_ }
            Write-Warning "Standard uninstall cleanup failed: $($_.Exception.Message)"
        }
    }
    try {
        $pr644PortableEvidence = Join-Path $EvidenceRoot 'portable-runtime'
        New-Item -ItemType Directory -Force -Path $pr644PortableEvidence | Out-Null
        foreach ($pr644Portable in @(Get-ChildItem -LiteralPath $env:RUNNER_TEMP -Directory -Filter 'gesher-portable-runtime-*')) {
            if ($pr644Portable.FullName -notin $script:Pr644ValidationState.PortableRootsBefore) {
                Copy-Pr644ValidationEvidence (Join-Path $pr644Portable.FullName 'logs') (Join-Path $pr644PortableEvidence $pr644Portable.Name) -Recurse
            }
        }
        [ordered]@{
            StartedUtc = $script:Pr644ValidationState.StartedUtc.ToString('o')
            FinishedUtc = [DateTime]::UtcNow.ToString('o')
            EnteredInstalledStep = $script:Pr644ValidationState.EnteredInstalledStep
            Failure = $(if ($script:Pr644ValidationState.Failure) { $script:Pr644ValidationState.Failure | Out-String })
            CleanupFailure = $(if ($script:Pr644ValidationState.CleanupFailure) { $script:Pr644ValidationState.CleanupFailure | Out-String })
            EvidenceErrors = @($script:Pr644ValidationState.EvidenceErrors)
        } | ConvertTo-Json -Depth 5 |
            Set-Content -LiteralPath (Join-Path $EvidenceRoot 'pr644-validation/installed-result.json') -Encoding utf8NoBOM
    } catch {
        $script:Pr644ValidationState.EvidenceErrors.Add("Final evidence: $($_.Exception.Message)")
        Write-Warning "Final evidence collection failed: $($_.Exception.Message)"
    } finally {
        foreach ($pr644Name in $pr644PreviousEnvironment.Keys) {
            [Environment]::SetEnvironmentVariable($pr644Name, $pr644PreviousEnvironment[$pr644Name], 'Process')
        }
        Pop-Location
    }
}
if ($script:Pr644ValidationState.Failure) { throw $script:Pr644ValidationState.Failure }
if ($script:Pr644ValidationState.CleanupFailure) { throw $script:Pr644ValidationState.CleanupFailure }
if ($script:Pr644ValidationState.EvidenceErrors.Count) {
    throw ($script:Pr644ValidationState.EvidenceErrors -join [Environment]::NewLine)
}
