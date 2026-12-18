# Drowsiness Detection — ESP32-S3-N16R8

**English** | [Tiếng Việt](README.vi.md)

On-device driver drowsiness monitor built on an **ESP32-S3-N16R8 + OV5640**.
Camera → face detection → eye crop → 32×32 eye-state model (OCEC **v4**) →
PERCLOS → held local alert (buzzer/LED and Vietnamese voice cues in the desktop
app). PFLD-68 runs at 2 Hz for yawn and head-nod, which are counted and
reported only, not alarm inputs. Offline by design.

**Author:** Phuong Tran Duc ([@phuongproduc](https://github.com/phuongproduc)) · phuongproductions2909@gmail.com

> Bench/demo prototype — **not** DDAW type-approved or Euro NCAP scored. See
> [`docs/safety_conformance.md`](docs/safety_conformance.md) for the clause-by-clause gap analysis.

## Recognition flow

```mermaid
flowchart LR
    CAM["OV5640<br/>VGA JPEG"] --> DEC["JPEG decode<br/>RGB888"]
    DEC --> FACE["Face detection<br/>MSR + MNP box & keypoints"]
    FACE --> CROP["Eye crop 32×32 grey<br/>0.604 × IOD"]
    CROP --> OCEC["OCEC v4 int8<br/>eye-state model"]
    OCEC --> P["p(closed) + observability"]
    P --> PERCLOS["Observability FSM<br/>+ PERCLOS 1 s window"]
    PERCLOS --> LVL{"Level"}

    LVL -->|"Awake"| SILENT["Silent"]
    LVL -->|"Drowsy"| PROMPT["Prompt"]
    LVL -->|"Microsleep"| ALARM["Held alarm<br/>buzzer + LED + ACK"]
    LVL -->|"Unreliable / eyes hidden"| NOALARM["Reported<br/>no alarm"]

    FACE -.->|"2 Hz"| PFLD["PFLD-68 landmarks"]
    PFLD -.-> MAR["MAR → yawn count<br/>reported only"]
    PFLD -.-> NOD["6-point PnP pitch → nod count<br/>reported only"]

    LVL -.->|"state + telemetry"| LINK["UDP 5 Hz / TCP / MQTT / HTTP"]
    LINK -.-> DESK["Desktop app<br/>Vietnamese voice cues + SQLite"]
    LINK -.-> SERVER["Ingest server<br/>SQLite / SQL Server / MySQL"]
```

The alarm is decided and held **on the device**; the network, desktop app and
server only receive telemetry and never gate the buzzer/LED.

## Project structure

```
drowsiness_detection/
├── firmware/          ESP-IDF v5.3.5 app for ESP32-S3-N16R8
│   ├── main/          camera, MSR+MNP face detect, OCEC eye state, PFLD-68/MAR, PERCLOS, alarm, net
│   ├── models/        embedded .espdl models (OCEC v4 32×32, face detectors, PFLD-68)
│   ├── prebuilt/      ready-to-flash binaries (bootloader, partition table, ota_data, drowsiness.bin)
│   └── test/          host unit tests (no hardware or ESP-IDF needed)
├── desktop/           WinForms .NET Framework 4.6.2 operator app + test mode
├── server/            Python ingest server (UDP/TCP/MQTT), SQLite/MySQL/SQL Server, HTTP API, ETL
├── tools/             Python pipeline
│   ├── label/  data/  train/  deploy/  adapt/
├── data/              local datasets/manifests (git-ignored)
│   └── models/v4/     committed final model (pt, onnx, int8-ready, espdl, info, json, eval)
├── docs/              results, architecture, protocol, ethics, quantisation, safety baseline
├── hardware/          KiCad schematic/PCB
├── LICENSE            MIT licence (code)
├── README.md          this file (English)
├── README.vi.md       Vietnamese README
├── esp32-s3-wroom-1_wroom-1u_datasheet_en.pdf
└── OV5640.PDF
```

## Setup

### 1. Firmware (ESP32-S3-N16R8 + OV5640)

Requirements: ESP-IDF v5.3.5, board with 16 MB flash + 8 MB PSRAM, OV5640 camera.
Build and flash (adjust `COM9` to your port):

```powershell
cd firmware
cmd /c "C:\Espressif\esp-idf\export.bat && idf.py set-target esp32s3 && idf.py build"
cmd /c "C:\Espressif\esp-idf\export.bat && idf.py -p COM9 flash monitor"
```

No build needed: `firmware/prebuilt/` holds the v4 image. Flash it from an
ESP-IDF shell with:

```powershell
esptool.py --chip esp32s3 -p COM9 -b 460800 write_flash --flash_mode dio --flash_size 16MB --flash_freq 80m `
  0x0 firmware/prebuilt/bootloader.bin 0x8000 firmware/prebuilt/partition-table.bin `
  0x10000 firmware/prebuilt/ota_data_initial.bin 0x20000 firmware/prebuilt/drowsiness.bin
```

### 2. Desktop app (Windows)

Requirements: Windows + MSBuild 18 (.NET Framework 4.6.2); no .NET SDK, NuGet or
Internet needed. Close `Drowsy.exe` before rebuilding.

```powershell
.\desktop\run.ps1          # build and start the operator app
.\desktop\test.ps1         # host tests (301 checks)
.\desktop\selftest.ps1     # loopback UDP/TCP self-test (22 checks)
```

The app binds UDP 5000, TCP 5001 and MQTT `127.0.0.1:1194`. Do **not** run
`server/` at the same time. State lives in `%LOCALAPPDATA%\Drowsy\`; press
**Start monitoring** before using Test mode.

### 3. Server (optional, Python 3.11)

Requirements: `paho-mqtt` (plus `pyodbc` for SQL Server or `pymysql` for MySQL).

```powershell
cd server
python -m drowsy.selftest
python -m drowsy.main --db sqlite:data/server.db   # UDP 5000, TCP 5001, HTTP 8080
```

### 4. Python tools and model pipeline

Use Python 3.11 in `.venv-ppq` (esp-ppq pins its own torch/onnx versions).
Committed model is **v4** in `data/models/v4/`; datasets, raw clips, crops and
manifests under `data/` are local-only (see [`docs/datasets.md`](docs/datasets.md)).

```powershell
python -m venv .venv-ppq
.\.venv-ppq\Scripts\python.exe -m pip install esp-ppq onnx onnxruntime opencv-python-headless numpy mediapipe==1.2.3

.\.venv-ppq\Scripts\python.exe -m tools.label.selftest
.\.venv-ppq\Scripts\python.exe -m tools.train.selftest
.\.venv-ppq\Scripts\python.exe -m tools.deploy.fold_export --selftest
```

Training, quantisation and evaluation details: [`docs/quantisation.md`](docs/quantisation.md),
[`docs/SUMMARY.md`](docs/SUMMARY.md), [`docs/results.md`](docs/results.md).

### Tests

```powershell
.\firmware\test\run_tests.ps1    # 1,438 host checks, 0 failures
.\desktop\test.ps1               # 301 host checks, 0 failures
cd server; python -m drowsy.selftest
```

## Limitations (short)

- Research/bench prototype: not compliant with EU 2021/1341 (DDAW) or Euro NCAP
  2026 Driver Monitoring; evidence volume, KSS data and in-vehicle validation
  are missing.
- Self-recorded data is one subject (4 clips, 2 with glasses): no
  driver-independent claim. MRL grouped CV: 0.927 mean balanced accuracy,
  0.728 worst subject (`mrl_s0021`).
- Board runs ~3 fps; alert latency is dominated by the 1 s PERCLOS window and
  EMA tail. Glasses, night/IR, backlight and in-vehicle framing are still
  under-measured.
- Yawn and nod counts are reported only and do not trigger the alarm.
- No TLS/auth on device HTTP endpoints (`/snapshot`, `/stream`, `/frame`); no
  fault/heartbeat state if the model fails to initialise.
- Dataset licences are research-only/non-commercial; no datasets, crops,
  manifests or raw clips are committed.

## Docs

| File | Contents |
|---|---|
| [`docs/SUMMARY.md`](docs/SUMMARY.md) | Project state and key decisions |
| [`docs/results.md`](docs/results.md) | All measured numbers and caveats |
| [`docs/architecture.md`](docs/architecture.md) | Runtime flow, storage, timing budget |
| [`docs/protocol.md`](docs/protocol.md) | Device ↔ server wire protocol |
| [`docs/safety_conformance.md`](docs/safety_conformance.md) | EU DDAW + Euro NCAP 2026 gap analysis |
| [`docs/ethics.md`](docs/ethics.md) | Consent, retention, network posture |
| [`firmware/README.md`](firmware/README.md), [`desktop/README.md`](desktop/README.md), [`server/README.md`](server/README.md) | Component details |

## License

Code is released under the [MIT License](LICENSE). Third-party datasets and
models remain under their own licences (see [`docs/datasets.md`](docs/datasets.md)).
