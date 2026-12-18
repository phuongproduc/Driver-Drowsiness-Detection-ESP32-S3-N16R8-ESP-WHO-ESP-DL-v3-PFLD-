# Build, then launch the WinForms app.  The app itself is the server, so the
# Python server must not be running at the same time (UDP 5000 / TCP 5001).
$ErrorActionPreference = "Stop"

& (Join-Path $PSScriptRoot "build.ps1")
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Start-Process (Join-Path $PSScriptRoot "app\bin\Drowsy.exe")