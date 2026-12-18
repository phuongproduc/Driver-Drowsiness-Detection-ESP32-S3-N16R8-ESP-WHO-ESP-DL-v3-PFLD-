#requires -Version 5.1
# Build and run the host-side unit tests. No ESP32 and no ESP-IDF needed.
$ErrorActionPreference = "Stop"

$here = $PSScriptRoot                       # firmware/test
$fw = Split-Path -Parent $here              # firmware
$root = Split-Path -Parent $fw              # repo root
Push-Location $root
try {
    $out = Join-Path $fw "build-host"
    New-Item -ItemType Directory -Force -Path $out | Out-Null

    $suites = @(
        @{ name = "geometry"; src = "firmware/test/geometry_test.cpp"; dep = @("firmware/main/geometry.cpp") },
        @{ name = "observability"; src = "firmware/test/observability_test.cpp"; dep = @() },
        @{ name = "unverified"; src = "firmware/test/unverified_test.cpp"; dep = @() },
        @{ name = "eye_quality"; src = "firmware/test/eye_quality_test.cpp"; dep = @("firmware/main/eye_quality.cpp") },
        @{ name = "monitor";  src = "firmware/test/monitor_test.cpp";  dep = @("firmware/main/drowsiness.cpp") },
        @{ name = "calibration"; src = "firmware/test/calibration_test.cpp"; dep = @("firmware/main/calibration.cpp") },
        @{ name = "alarm";    src = "firmware/test/alarm_test.cpp";    dep = @("firmware/main/alarm.cpp") },
        @{ name = "yawn";     src = "firmware/test/yawn_test.cpp";     dep = @("firmware/main/yawn.cpp") },
        @{ name = "nod";      src = "firmware/test/nod_test.cpp";      dep = @("firmware/main/nod.cpp") },
        @{ name = "pnp";      src = "firmware/test/pnp_test.cpp";      dep = @("firmware/main/pnp.cpp") },
        @{ name = "reporter"; src = "firmware/test/reporter_test.cpp"; dep = @(
            "firmware/main/reporter.cpp",
            "firmware/main/json_writer.cpp",
            "firmware/main/ack_tracker.cpp",
            "firmware/main/drowsiness.cpp"
        ) }
    )

    foreach ($s in $suites) {
        $exe = Join-Path $out "$($s.name)_test.exe"
        Write-Host "== building $($s.name)_test ==" -ForegroundColor Cyan
        python -m ziglang c++ -std=c++17 -O1 -Wall -Wextra -o $exe $s.src $s.dep
        if ($LASTEXITCODE -ne 0) { throw "$($s.name)_test: compile failed" }
        & $exe
        if ($LASTEXITCODE -ne 0) { throw "$($s.name)_test: FAILED" }
    }
    Write-Host "all host tests passed" -ForegroundColor Green
} finally {
    Pop-Location
}
