# Download RT-BENE metadata and eye-patch tarballs into data/raw/rtbene.
#
# Licence: CC BY-NC-SA 4.0 -- research use only, commercial use NOT permitted.
# Do not redistribute the data. See data/raw/rtbene/README.md.
#
# Usage (from the project root):
#   powershell -ExecutionPolicy Bypass -File tools/data/download_rtbene.ps1

$ErrorActionPreference = "Stop"
$root = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$dir = Join-Path $root "data\raw\rtbene"
$meta = Join-Path $dir "meta"
New-Item -ItemType Directory -Force $dir | Out-Null
New-Item -ItemType Directory -Force $meta | Out-Null

$base = "https://zenodo.org/records/3685316/files"

function Get-ZenodoFile([string]$name, [string]$out) {
    if ((Test-Path $out) -and ((Get-Item $out).Length -gt 1000)) {
        Write-Host "skip $name"
        return
    }
    Write-Host "download $name"
    & curl.exe -L --retry 3 -C - -o $out "$base/$name?download=1"
    if ($LASTEXITCODE -ne 0) {
        throw "curl failed for $name (exit $LASTEXITCODE)"
    }
}

Get-ZenodoFile "rt_bene_subjects.csv" (Join-Path $meta "rt_bene_subjects.csv")

# s006 is marked `discarded` in rt_bene_subjects.csv; do not download it.
$subjects = 0..16 | Where-Object { $_ -ne 6 } | ForEach-Object { "s{0:D3}" -f $_ }
foreach ($s in $subjects) {
    Get-ZenodoFile "${s}_blink_labels.csv" (Join-Path $meta "${s}_blink_labels.csv")
    Get-ZenodoFile "${s}_noglasses_eyes.tar" (Join-Path $dir "${s}_noglasses_eyes.tar")
}

Write-Host "done. Import with:"
Write-Host "  .venv-ppq\Scripts\python.exe -m tools.data.rtbene"
