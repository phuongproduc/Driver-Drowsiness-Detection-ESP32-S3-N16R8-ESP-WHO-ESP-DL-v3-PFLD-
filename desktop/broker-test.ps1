# Real-broker test for the desktop app's MQTT subscriber.
#
# Starts a private Mosquitto on 127.0.0.1:11883 (loopback only, no persistence),
# runs `Drowsy.SelfTest.exe --mqtt`, and stops the broker.  This is the gate the
# loopback selftest cannot provide: a real broker delivers the messages, and the
# app's rows must appear in SQLite.
#
# Requires mosquitto.exe from the standard install used by the server live run.
$ErrorActionPreference = "Stop"

$mosq = "C:\Program Files\mosquitto\mosquitto.exe"
if (-not (Test-Path $mosq)) {
    throw "mosquitto.exe not found at $mosq"
}

& (Join-Path $PSScriptRoot "build.ps1")
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

$port = 11883
$dir = Join-Path $env:TEMP ("drowsy-broker-" + [guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Path $dir | Out-Null
$conf = Join-Path $dir "mosquitto.conf"
Set-Content -Path $conf -Encoding ASCII -Value @(
    "listener $port 127.0.0.1",
    "allow_anonymous true",
    "persistence false",
    "log_type error"
)

$proc = Start-Process -FilePath $mosq -ArgumentList @("-c", $conf) -PassThru `
    -WindowStyle Hidden -RedirectStandardOutput (Join-Path $dir "out.log") `
    -RedirectStandardError (Join-Path $dir "err.log")

$code = 1
try {
    $ready = $false
    for ($i = 0; $i -lt 50 -and -not $ready; $i++) {
        if ($proc.HasExited) { break }
        try {
            $c = New-Object Net.Sockets.TcpClient
            $c.Connect("127.0.0.1", $port)
            $c.Close()
            $ready = $true
        } catch {
            Start-Sleep -Milliseconds 100
        }
    }
    if (-not $ready) {
        throw "broker did not listen on 127.0.0.1:$port (see $dir\err.log)"
    }

    & (Join-Path $PSScriptRoot "selftest\bin\Drowsy.SelfTest.exe") --mqtt 127.0.0.1 $port
    $code = $LASTEXITCODE
}
finally {
    if ($proc -and -not $proc.HasExited) {
        Stop-Process -Id $proc.Id -Force
    }
    Remove-Item -Recurse -Force $dir -ErrorAction SilentlyContinue
}
exit $code
