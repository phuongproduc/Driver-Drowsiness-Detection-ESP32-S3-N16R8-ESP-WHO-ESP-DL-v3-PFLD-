# Host tests for the desktop app's protocol layer: JSON, wire validation,
# SQLite store, session/backfill state machine, MQTT codec and TCP framing.
# No socket is opened and no broker is needed.
$ErrorActionPreference = "Stop"

& (Join-Path $PSScriptRoot "build.ps1")
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

& (Join-Path $PSScriptRoot "tests\bin\Drowsy.Tests.exe")
exit $LASTEXITCODE