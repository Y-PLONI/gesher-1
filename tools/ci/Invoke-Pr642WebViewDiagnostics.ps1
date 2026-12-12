param(
  [Parameter(Mandatory)] [string] $SourceRoot,
  [Parameter(Mandatory)] [ValidateSet('baseline', 'current', 'input_only', 'windows_only')] [string] $Prefix
)
$ErrorActionPreference = 'Stop'
$source = (Resolve-Path -LiteralPath $SourceRoot).Path
$harness = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../..'))
$expectedSource = '1eca17f28418b420f9e667bfc1bead8418395723'
$actualSource = (& git -C $source rev-parse HEAD).Trim()
if ($LASTEXITCODE -ne 0 -or $actualSource -cne $expectedSource) { throw 'Unexpected diagnostic source checkout' }
& git -C $source diff --exit-code --quiet HEAD --
if ($LASTEXITCODE -ne 0) { throw 'Source must be unchanged before diagnostic instrumentation' }

$expectedTracks = @('30-graphics.ps1', '31-angle.ps1', '32-fonts.ps1')
if ($Prefix -in @('current', 'input_only')) { $expectedTracks += '33-input.ps1' }
if ($Prefix -in @('current', 'windows_only')) { $expectedTracks += '34-windows.ps1' }
$expectedTracks += @('36-popups.ps1', '37-webview.ps1')
$evidence = Join-Path $source "pr642-webview-$Prefix"
New-Item -ItemType Directory -Path $evidence -ErrorAction Stop | Out-Null
$originalRunner = Join-Path $source 'tests/windows/run-tests.ps1'
$generatedRunner = Join-Path $source 'tests/windows/pr642-generated-diagnostic.ps1'
if (Test-Path -LiteralPath $generatedRunner) { throw 'Diagnostic runner already exists' }
$saved = @{}
$exitCode = 1
Write-Host "DIAGNOSTIC_ONLY source=$expectedSource prefix=$Prefix; this is not a full shard or a required CI result"

try {
  # The artifact adapter has already verified the pristine source and bundle.
  # Overlay only the reviewed instrumentation; restore it after this run.
  $overlays = @('tests/windows/webview/Features.ps1', 'tests/windows/webview/TestServer.ps1')
  $overlayEvidence = @()
  foreach ($relative in $overlays) {
    $destination = Join-Path $source $relative
    $instrumented = Join-Path $harness $relative
    $saved[$destination] = [IO.File]::ReadAllBytes($destination)
    $before = (Get-FileHash -LiteralPath $destination -Algorithm SHA256).Hash
    Copy-Item -LiteralPath $instrumented -Destination $destination
    $overlayEvidence += [pscustomobject]@{
      Path = $relative
      OriginalSha256 = $before
      InstrumentedSha256 = (Get-FileHash -LiteralPath $destination -Algorithm SHA256).Hash
    }
  }

  # Use the original runner's full bootstrap, helpers and verdict. Only its
  # selected track plan is narrowed, explicitly, for this diagnostic copy.
  $runnerText = [IO.File]::ReadAllText($originalRunner)
  $anchor = 'if ($ListTracks) {'
  if ([regex]::Matches($runnerText, [regex]::Escape($anchor)).Count -ne 1) {
    throw 'Original runner selection point changed'
  }
  $namesLiteral = ($expectedTracks | ForEach-Object { "'$_'" }) -join ', '
  $selection = @'
if ($Shard -ne 'windowing' -or -not $trackPlan -or $FrameworkContractsOnly) {
  throw 'Diagnostic copy requires only the windowing bootstrap'
}
$diagnosticNames = @(__NAMES__)
$trackPlan.Tracks = @($trackPlan.Tracks | Where-Object { $_.Name -cin $diagnosticNames })
if (($trackPlan.Tracks.Name -join "`n") -cne ($diagnosticNames -join "`n")) {
  throw 'Diagnostic track membership or order differs from the declared prefix'
}

'@.Replace('__NAMES__', $namesLiteral)
  [IO.File]::WriteAllText($generatedRunner, $runnerText.Replace($anchor, $selection + $anchor), [Text.UTF8Encoding]::new($false))
  $tokens = $null; $errors = $null
  [void][Management.Automation.Language.Parser]::ParseFile($generatedRunner, [ref]$tokens, [ref]$errors)
  if ($errors) { throw "Cannot parse diagnostic runner: $errors" }
  $listed = @(& (Join-Path $PSHOME 'pwsh') -NoProfile -File $generatedRunner unused -Shard windowing -Web3Observer (Join-Path $source 'dist/web3_process_waits.exe') -ListTracks)
  if ($LASTEXITCODE -ne 0 -or ($listed -join "`n") -cne ($expectedTracks -join "`n")) {
    throw 'Actual diagnostic runner selection does not match the declared prefix'
  }
  $binaryEvidence = @()
  foreach ($relative in 'dist/webapp.apk', 'dist/gesher-app.jar', 'dist/dalvikvm.exe') {
    $path = Join-Path $source $relative
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) { throw "Missing verified input: $relative" }
    $binaryEvidence += [pscustomobject]@{ Path = $relative; Sha256 = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash }
  }
  [pscustomobject]@{
    DiagnosticOnly = $true
    SourceCheckout = $actualSource
    Prefix = $Prefix
    Tracks = $expectedTracks
    OriginalRunnerSha256 = (Get-FileHash -LiteralPath $originalRunner -Algorithm SHA256).Hash
    DiagnosticRunnerSha256 = (Get-FileHash -LiteralPath $generatedRunner -Algorithm SHA256).Hash
    Overlays = $overlayEvidence
    Binaries = $binaryEvidence
  } | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $evidence 'inputs.json') -Encoding utf8

  Push-Location $source
  try {
    # Preserve the child verdict after capturing its output, including failures.
    $PSNativeCommandUseErrorActionPreference = $false
    & (Join-Path $PSHOME 'pwsh') -NoProfile -File $generatedRunner dist -Shard windowing -Web3Observer dist/web3_process_waits.exe 2>&1 |
      Tee-Object -FilePath (Join-Path $evidence 'results.txt')
    $exitCode = $LASTEXITCODE
  } finally { Pop-Location }
} finally {
  foreach ($entry in $saved.GetEnumerator()) { [IO.File]::WriteAllBytes($entry.Key, $entry.Value) }
  if (Test-Path -LiteralPath $generatedRunner) { Remove-Item -LiteralPath $generatedRunner -Force }
}
Write-Host "DIAGNOSTIC_ONLY prefix=$Prefix exit=$exitCode; no canonical CI receipt or gate is published"
exit $exitCode
