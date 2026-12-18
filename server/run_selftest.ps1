# Host self-test for the ingest server. No broker, no MySQL, no device.
Set-Location $PSScriptRoot
python -m drowsy.selftest
exit $LASTEXITCODE
