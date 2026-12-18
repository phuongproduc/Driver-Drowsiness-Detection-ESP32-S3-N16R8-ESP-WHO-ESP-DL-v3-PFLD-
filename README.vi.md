# Phát hiện buồn ngủ — ESP32-S3-N16R8

Hệ thống giám sát buồn ngủ tài xế chạy hoàn toàn trên thiết bị, xây dựng cho
**ESP32-S3-N16R8 + OV5640**. Camera → phát hiện khuôn mặt → cắt vùng mắt → mô
hình trạng thái mắt 32×32 (OCEC **v4**) → PERCLOS → cảnh báo cục bộ được giữ
(còi/LED và giọng nói tiếng Việt trên ứng dụng desktop). PFLD-68 chạy ở 2 Hz để
tính ngáp và gật đầu; hai chỉ số này chỉ được đếm và báo cáo, không phải đầu vào
cảnh báo. Hoạt động offline theo thiết kế.

**Tác giả:** Phuong Tran Duc ([@phuongproduc](https://github.com/phuongproduc)) · phuongproductions2909@gmail.com

> Nguyên mẫu thử nghiệm/đặt bàn — **không** phải thiết bị được phê duyệt kiểu DDAW
> và không được Euro NCAP chấm điểm. Xem
> [`docs/safety_conformance.md`](docs/safety_conformance.md) để biết phân tích
> từng điều khoản còn thiếu.

[English](README.md) | **Tiếng Việt**

## Sơ đồ luồng nhận diện

```mermaid
flowchart LR
    CAM["OV5640<br/>VGA JPEG"] --> DEC["Giải mã JPEG<br/>RGB888"]
    DEC --> FACE["Phát hiện khuôn mặt<br/>MSR + MNP box & keypoints"]
    FACE --> CROP["Cắt vùng mắt 32×32 xám<br/>0.604 × IOD"]
    CROP --> OCEC["OCEC v4 int8<br/>mô hình trạng thái mắt"]
    OCEC --> P["p(closed) + observability"]
    P --> PERCLOS["FSM quan sát<br/>+ PERCLOS cửa sổ 1 s"]
    PERCLOS --> LVL{"Mức trạng thái"}

    LVL -->|"Awake"| SILENT["Im lặng"]
    LVL -->|"Drowsy"| PROMPT["Nhắc nhẹ"]
    LVL -->|"Microsleep"| ALARM["Giữ cảnh báo<br/>còi + LED + ACK"]
    LVL -->|"Unreliable / khuất mắt"| NOALARM["Báo trạng thái<br/>không còi"]

    FACE -.->|"2 Hz"| PFLD["68 điểm mốc PFLD-68"]
    PFLD -.-> MAR["MAR → đếm ngáp<br/>chỉ báo cáo"]
    PFLD -.-> NOD["6-point PnP pitch → đếm gật đầu<br/>chỉ báo cáo"]

    LVL -.->|"trạng thái + telemetry"| LINK["UDP 5 Hz / TCP / MQTT / HTTP"]
    LINK -.-> DESK["Ứng dụng desktop<br/>giọng nói tiếng Việt + SQLite"]
    LINK -.-> SERVER["Server thu nhận<br/>SQLite / SQL Server / MySQL"]
```

Cảnh báo được quyết định và giữ **trên thiết bị**; mạng, ứng dụng desktop và
server chỉ nhận telemetry, không bao giờ điều khiển còi/LED.

## Cấu trúc dự án

```
drowsiness_detection/
├── firmware/          ứng dụng ESP-IDF v5.3.5 cho ESP32-S3-N16R8
│   ├── main/          camera, phát hiện mặt MSR+MNP, trạng thái mắt OCEC, PFLD-68/MAR, PERCLOS, cảnh báo, mạng
│   ├── models/        model .espdl nhúng (OCEC v4 32×32, phát hiện mặt, PFLD-68)
│   ├── prebuilt/      binary sẵn sàng nạp (bootloader, partition table, ota_data, drowsiness.bin)
│   └── test/          unit test chạy trên host (không cần phần cứng hay ESP-IDF)
├── desktop/           ứng dụng WinForms .NET Framework 4.6.2 + test mode
├── server/            server thu nhận Python (UDP/TCP/MQTT), SQLite/MySQL/SQL Server, HTTP API, ETL
├── tools/             pipeline Python
│   ├── label/  data/  train/  deploy/  adapt/
├── data/              dataset/manifest cục bộ (đã git-ignore)
│   └── models/v4/     model cuối cùng được commit (pt, onnx, int8-ready, espdl, info, json, eval)
├── docs/              kết quả, kiến trúc, giao thức, đạo đức, lượng tử hóa, chuẩn an toàn
├── hardware/          sơ đồ/mạch KiCad
├── LICENSE            giấy phép MIT (code)
├── README.md          bản tiếng Anh
├── README.vi.md       bản tiếng Việt
├── esp32-s3-wroom-1_wroom-1u_datasheet_en.pdf
└── OV5640.PDF
```

## Hướng dẫn cài đặt

### 1. Firmware (ESP32-S3-N16R8 + OV5640)

Yêu cầu: ESP-IDF v5.3.5, board 16 MB flash + 8 MB PSRAM, camera OV5640.
Build và nạp (đổi `COM9` theo cổng thực tế):

```powershell
cd firmware
cmd /c "C:\Espressif\esp-idf\export.bat && idf.py set-target esp32s3 && idf.py build"
cmd /c "C:\Espressif\esp-idf\export.bat && idf.py -p COM9 flash monitor"
```

Không cần build: `firmware/prebuilt/` chứa sẵn ảnh v4. Nạp từ shell ESP-IDF bằng:

```powershell
esptool.py --chip esp32s3 -p COM9 -b 460800 write_flash --flash_mode dio --flash_size 16MB --flash_freq 80m `
  0x0 firmware/prebuilt/bootloader.bin 0x8000 firmware/prebuilt/partition-table.bin `
  0x10000 firmware/prebuilt/ota_data_initial.bin 0x20000 firmware/prebuilt/drowsiness.bin
```

### 2. Ứng dụng desktop (Windows)

Yêu cầu: Windows + MSBuild 18 (.NET Framework 4.6.2); không cần .NET SDK, NuGet
hay Internet. Đóng `Drowsy.exe` trước khi build lại.

```powershell
.\desktop\run.ps1          # build và chạy ứng dụng vận hành
.\desktop\test.ps1         # test host (301 checks)
.\desktop\selftest.ps1     # self-test UDP/TCP loopback (22 checks)
```

Ứng dụng bind UDP 5000, TCP 5001 và MQTT `127.0.0.1:1194`. **Không** chạy
`server/` cùng lúc. Dữ liệu lưu tại `%LOCALAPPDATA%\Drowsy\`; bấm
**Start monitoring** trước khi dùng Test mode.

### 3. Server (tùy chọn, Python 3.11)

Yêu cầu: `paho-mqtt` (thêm `pyodbc` cho SQL Server hoặc `pymysql` cho MySQL).

```powershell
cd server
python -m drowsy.selftest
python -m drowsy.main --db sqlite:data/server.db   # UDP 5000, TCP 5001, HTTP 8080
```

### 4. Công cụ Python và pipeline model

Dùng Python 3.11 trong `.venv-ppq` (esp-ppq ghim phiên bản torch/onnx riêng).
Model được commit là **v4** trong `data/models/v4/`; dataset, clip gốc, crop và
manifest trong `data/` chỉ lưu cục bộ (xem [`docs/datasets.md`](docs/datasets.md)).

```powershell
python -m venv .venv-ppq
.\.venv-ppq\Scripts\python.exe -m pip install esp-ppq onnx onnxruntime opencv-python-headless numpy mediapipe==1.2.3

.\.venv-ppq\Scripts\python.exe -m tools.label.selftest
.\.venv-ppq\Scripts\python.exe -m tools.train.selftest
.\.venv-ppq\Scripts\python.exe -m tools.deploy.fold_export --selftest
```

Chi tiết huấn luyện, lượng tử hóa và đánh giá: [`docs/quantisation.md`](docs/quantisation.md),
[`docs/SUMMARY.md`](docs/SUMMARY.md), [`docs/results.md`](docs/results.md).

### Kiểm thử

```powershell
.\firmware\test\run_tests.ps1    # 1.438 check host, 0 lỗi
.\desktop\test.ps1               # 301 check host, 0 lỗi
cd server; python -m drowsy.selftest
```

## Hạn chế (tóm tắt)

- Nguyên mẫu nghiên cứu/đặt bàn: chưa tuân thủ EU 2021/1341 (DDAW) hay Euro NCAP
  2026 Driver Monitoring; còn thiếu khối lượng bằng chứng, dữ liệu KSS và kiểm
  chứng trên xe.
- Dữ liệu tự quay chỉ có một người (4 clip, 2 clip đeo kính): không thể kết luận
  độc lập với tài xế. MRL grouped CV: balanced accuracy trung bình 0.927, người
  kém nhất 0.728 (`mrl_s0021`).
- Board chạy ~3 fps; độ trễ cảnh báo chủ yếu do cửa sổ PERCLOS 1 s và đuôi EMA.
  Kính, ban đêm/IR, ngược sáng và bố cục trong xe vẫn chưa được đo đầy đủ.
- Đếm ngáp và gật đầu chỉ để báo cáo, không kích hoạt cảnh báo.
- Endpoint HTTP trên thiết bị (`/snapshot`, `/stream`, `/frame`) không có
  TLS/auth; chưa có trạng thái lỗi/heartbeat nếu model khởi tạo thất bại.
- Giấy phép các dataset chỉ cho nghiên cứu/phi thương mại; không commit
  dataset, crop, manifest hay clip gốc.

## Tài liệu

| File | Nội dung |
|---|---|
| [`docs/SUMMARY.md`](docs/SUMMARY.md) | Trạng thái dự án và các quyết định chính |
| [`docs/results.md`](docs/results.md) | Toàn bộ số liệu đo được và lưu ý |
| [`docs/architecture.md`](docs/architecture.md) | Luồng chạy, lưu trữ, ngân sách thời gian |
| [`docs/protocol.md`](docs/protocol.md) | Giao thức truyền thông thiết bị ↔ server |
| [`docs/safety_conformance.md`](docs/safety_conformance.md) | Phân tích khoảng trống EU DDAW + Euro NCAP 2026 |
| [`docs/ethics.md`](docs/ethics.md) | Đồng thuận, lưu trữ, chính sách mạng |
| [`firmware/README.md`](firmware/README.md), [`desktop/README.md`](desktop/README.md), [`server/README.md`](server/README.md) | Chi tiết từng thành phần |

## Giấy phép

Code được phát hành theo [MIT License](LICENSE). Dataset và model của bên thứ ba
vẫn tuân theo giấy phép riêng của chúng (xem [`docs/datasets.md`](docs/datasets.md)).
