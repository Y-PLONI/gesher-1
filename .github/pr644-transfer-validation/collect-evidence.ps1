# Observe only the disposable synthetic profile created by the original test.
# Keep diagnostics out of the transfer payload and never copy application data.
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. "$PSScriptRoot/../../tests/windows/shell/PrivateRuntimeLogs.ps1"
if ($env:CI -ne 'true' -or $env:GITHUB_ACTIONS -ne 'true' -or -not $env:RUNNER_TEMP) {
    throw 'Transfer evidence requires the disposable GitHub CI host.'
}
$destination = Join-Path $PWD 'out/transfer-evidence'
$null = New-Item -ItemType Directory -Force $destination
$profiles = @(Get-ChildItem -LiteralPath $env:RUNNER_TEMP -Directory -Filter 'gesher-synthetic-transfer-*' |
    Where-Object { $_.Name -match '^gesher-synthetic-transfer-[0-9a-f]{32}$' })
foreach ($work in $profiles) {
    if (($work.Attributes -band [IO.FileAttributes]::ReparsePoint) -ne 0) { throw 'Synthetic evidence workspace is a link.' }
    $profile = Join-Path $work.FullName 'GesherPortable/Data'
    if (-not (Test-Path -LiteralPath $profile -PathType Container)) { continue }
    $realm = Get-GesherPrivateRealmForTest $profile
    $target = Join-Path $destination $work.Name
    $null = New-Item -ItemType Directory -Force $target
    [ordered]@{ Profile=$profile; Realm=$realm; Source=$env:GITHUB_SHA; Job=$env:GITHUB_JOB
        WindowsBuild=[Environment]::OSVersion.Version.Build } |
        ConvertTo-Json | Set-Content -LiteralPath (Join-Path $target 'observation.json') -Encoding utf8NoBOM
    Write-GesherPrivateOperatorFailureForTest $profile
    $logs = Join-Path $realm 'logs'
    if (Test-Path -LiteralPath $logs -PathType Container) {
        $null = New-Item -ItemType Directory -Force (Join-Path $target 'logs')
        Get-ChildItem -LiteralPath $logs -File | Where-Object { $_.Name -match '\.log(cat)?$' } |
            ForEach-Object { Copy-Item -LiteralPath $_.FullName -Destination (Join-Path $target 'logs') }
    }
    $startup = Join-Path $realm 'protected-startup.log'
    if (Test-Path -LiteralPath $startup -PathType Leaf) {
        Copy-Item -LiteralPath $startup -Destination (Join-Path $target 'protected-startup.log')
    }
}
$broker = Join-Path ([Environment]::GetFolderPath('ProgramFiles')) 'Gesher Raw USB Broker'
foreach ($name in 'protected-startup.log', 'protected-installation.log') {
    $path = Join-Path $broker $name
    if (Test-Path -LiteralPath $path -PathType Leaf) { Copy-Item -LiteralPath $path -Destination $destination }
}
