# Real APK -> Java WebView provider -> native Host -> WebView2 process failures.
# No synthetic EVENT_PROCESS_FAILED and no production fixture switches. The APK
# uses reflection only to issue CDP to its own host. Headless crash dialogs are
# disabled so the unhandled tests can assert the process's actual exit code.
foreach ($case in @(
  @{ Name = 'RendererHandled'; Code = 0; Background = 'false'; Handled = 'true' },
  @{ Name = 'BrowserHandled'; Code = 0; Background = 'false'; Handled = 'true' },
  @{ Name = 'RendererUnhandled'; Code = 1; Background = 'false'; Handled = 'false' },
  @{ Name = 'BrowserUnhandled'; Code = 1; Background = 'false'; Handled = 'false' },
  @{ Name = 'BackgroundUnhandled'; Code = 1; Background = 'true'; Handled = 'false' }
)) {
  $name = $case.Name
  $problems = @()
  $data = Join-Path $env:RUNNER_TEMP ("webview-process-$name-" + [Guid]::NewGuid().ToString('N'))
  $log = "$data.log"
  New-Item -ItemType Directory -Path $data -Force | Out-Null
  $arguments = @($dvmWebView) + @('com.gesher.app.Main', '--window', '--display', '400x400@160',
    '--data-dir', (NoDrive $data), '--activity', ('com.gesher.webapp.ProcessFailureActivity$' + $name),
    (NoDrive "$Dir/webapp.apk"))
  $quoted = ($arguments | ForEach-Object { '"' + $_ + '"' }) -join ' '
  $psi = [Diagnostics.ProcessStartInfo]::new('cmd.exe', "/d /s /c `"`"$Dir/dalvikvm.exe`" $quoted > `"$log`" 2>&1`"")
  $psi.UseShellExecute = $false
  $psi.Environment['GESHER_CRASH_DIALOGS'] = '0'
  $p = [Diagnostics.Process]::Start($psi)
  try {
    if (-not $p.WaitForExit(240000)) {
      $p.Kill($true)
      $p.WaitForExit()
      $problems += 'process did not end within 240 seconds'
    } elseif ($p.ExitCode -ne $case.Code) {
      $problems += "exit $($p.ExitCode), expected $($case.Code)"
    }
    $text = if (Test-Path -LiteralPath $log) { [IO.File]::ReadAllText($log) } else { '' }
    $callback = "WebView process fixture: onRenderProcessGone handled=$($case.Handled) background=$($case.Background)"
    if (-not $text.Contains($callback)) { $problems += 'missing actual provider callback' }
    if ($case.Handled -eq 'true') {
      $pass = "PASS WebView process fixture: $name handled=true new-view-js cookie-service no-auto-navigation"
      if (-not $text.Contains($pass)) { $problems += 'no verified replacement view and cookie service' }
    } elseif (-not $text.Contains('com.gesher.app.webview.WebViewProcessFailure')) {
      $problems += 'whole-app uncaught failure was not the typed WebView process failure'
    }
    if ($text.Contains('FAIL WebView process fixture:')) { $problems += 'APK assertion failed' }
    if ($problems.Count) {
      Write-Host "FAIL  WebView real process failure: $name ($($problems -join '; '))"
      Write-Host $text
      $script:failed++
    } else {
      Write-Host "PASS  WebView real process failure: $name (provider callback, exit $($case.Code))"
    }
  } finally {
    $p.Dispose()
  }
}
