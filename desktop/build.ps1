# Build the whole desktop solution with the toolchain already on this machine:
# MSBuild 18 (VS Build Tools) + Roslyn, targeting .NET Framework 4.6.2.
# No .NET SDK, no NuGet, no Internet.
$ErrorActionPreference = "Stop"

$msb = "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\MSBuild\Current\Bin\MSBuild.exe"
if (-not (Test-Path $msb)) {
    throw "MSBuild 18 not found at $msb"
}

$root = $PSScriptRoot
$projects = @(
    "core\Drowsy.Core.csproj",
    "tests\Drowsy.Tests.csproj",
    "app\Drowsy.App.csproj",
    "selftest\Drowsy.SelfTest.csproj"
)

foreach ($p in $projects) {
    Write-Host "== $p"
    & $msb (Join-Path $root $p) /p:Configuration=Release /v:minimal /nologo
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}

Write-Host ""
Write-Host "build ok:"
Write-Host "  app     desktop\app\bin\Drowsy.exe"
Write-Host "  tests   desktop\tests\bin\Drowsy.Tests.exe"
Write-Host "  selftest desktop\selftest\bin\Drowsy.SelfTest.exe"