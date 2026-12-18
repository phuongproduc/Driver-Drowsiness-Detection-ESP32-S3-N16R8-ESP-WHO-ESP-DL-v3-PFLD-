# Headless end-to-end check of the app's ingest.  Binds UDP 15000 and TCP 15001
# on this machine only (loopback), sends the same payloads the firmware sends,
# and reads the B/A lines back.  No WiFi, no board, no broker, no Internet.
$ErrorActionPreference = "Stop"

& (Join-Path $PSScriptRoot "build.ps1")
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

& (Join-Path $PSScriptRoot "selftest\bin\Drowsy.SelfTest.exe")
exit $LASTEXITCODE