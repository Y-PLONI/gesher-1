# Diagnostic-only packaging: the production recipe with authenticated current
# runtime files and a freshly rebuilt production authority. CI installers are
# unsigned, as in the original package job; no signing identity is invented.
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$iscc = "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe"
$hebrew = Join-Path (Split-Path $iscc) 'Languages\Hebrew.isl'
if (-not (Test-Path $iscc) -or -not (Test-Path $hebrew)) {
    choco upgrade innosetup --no-progress -y | Out-Null
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}
$version = python tools/ci/release_version.py
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
"Installer version: $version" | Tee-Object -Append $env:GITHUB_STEP_SUMMARY
& $iscc /Qp "/DBuildDir=$PWD\dist" "/DAppVersion=$version" "/DFilesystemToolsDir=$PWD\transfer-inputs\filesystem\filesystem-tools" "/O$PWD\usb-authority-installer" tools\package\gesher-usb-broker.iss
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
Copy-Item -LiteralPath "usb-authority-installer\gesher-usb-broker-setup-$version.exe" -Destination 'dist\protected-runtime-setup.exe'
& $iscc /Qp "/DBuildDir=$PWD\dist" "/DAppVersion=$version" "/O$PWD\installer" tools\package\gesher.iss
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
$installer = Get-Item -LiteralPath "installer\gesher-setup-$version.exe"
python tests/e2e/runtime_provenance.py capture --dist dist --package tools/package --installer $installer.FullName
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
$checksum = (Get-FileHash -LiteralPath $installer.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
"$checksum  $($installer.Name)" | Set-Content -LiteralPath 'installer\SHA256SUMS.txt' -Encoding ascii
tools/package/package-portable.ps1 -BuildDir "$PWD/dist" -OutDir "$PWD/installer" -Version $version
python .github/pr644-transfer-validation/validate.py record-package
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
Get-ChildItem installer
