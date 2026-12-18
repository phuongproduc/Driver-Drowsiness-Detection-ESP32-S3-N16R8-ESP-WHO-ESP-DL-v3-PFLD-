# Sơ đồ nguyên lý ESP32-S3 + OV5640

Thư mục này chứa bản vẽ KiCad cho phần ghép nối của hệ thống phát hiện buồn ngủ.

## Tệp chính

| Tệp | Nội dung |
|---|---|
| `drowsy_schematic.kicad_pro` | Project KiCad 10 |
| `drowsy_schematic.kicad_sch` | Sơ đồ nguyên lý A3, ký hiệu nhúng trong file |
| `generate_schematic.py` | Script sinh lại file `.kicad_sch` |
| `output/drowsy_schematic.pdf` | Bản màu |
| `output/so_do_nguyen_ly_bw.pdf` | Bản đen trắng để in |
| `output/drowsy_schematic.svg` | SVG |
| `output/drowsy_schematic.png` | PNG màu xem nhanh |
| `output/so_do_nguyen_ly_bw.png` | PNG đen trắng xem nhanh |

Bản đã chép sang báo cáo:

- `BAO_CAO_DATN/Figures/so_do_nguyen_ly.pdf`
- `BAO_CAO_DATN/Figures/so_do_nguyen_ly.png`
- `BAO_CAO_DATN/Figures/so_do_nguyen_ly_color.pdf`

## Cách xuất lại

`kicad-cli` của KiCad 10 không có lệnh tạo schematic mới; nó dùng để kiểm tra và xuất bản vẽ. File `.kicad_sch` được sinh bằng script, sau đó xuất bằng CLI:

```powershell
cd hardware\drowsy_schematic
python generate_schematic.py

$cli = 'C:\Program Files\KiCad\10.0\bin\kicad-cli.exe'
& $cli sch export pdf -o output\drowsy_schematic.pdf drowsy_schematic.kicad_sch
& $cli sch export pdf --black-and-white -o output\so_do_nguyen_ly_bw.pdf drowsy_schematic.kicad_sch
& $cli sch export svg -o output drowsy_schematic.kicad_sch
```

Mở `drowsy_schematic.kicad_pro` bằng KiCad nếu cần sửa trực tiếp.

## Nội dung bản vẽ

- Nguồn USB 5 V vào qua J3, qua AMS1117-3.3 thành rail +3V3; có tụ 10 µF và 100 nF.
- ESP32-S3-WROOM-1 (U1), 41 chân, hiển thị đầy đủ tên chân.
- Camera OV5640 DVP 8 bit (J1): XCLK, SIOD, SIOC, VSYNC, HREF, PCLK, D0–D7.
- Còi tích cực ở GPIO21, LED đỏ GPIO47, LED xanh GPIO48, nút xác nhận GPIO14 và nút BOOT GPIO0.
- Cầu USB-UART CH343 qua UART0 (TXD0/RXD0), EN và BOOT.
- Các chân không dùng được đánh dấu no-connect: IO19/IO20 (USB native), IO35–IO42 (flash/PSRAM), IO45/IO46 và các chân strapping.

## Lưu ý

- Thứ tự chân camera trong bản vẽ là theo tên tín hiệu, không khẳng định thứ tự cáp FPC của mọi module OV5640. Phải đối chiếu cáp/module thực tế trước khi đấu.
- Còi đang đấu trực tiếp vào GPIO21 theo thiết kế firmware. Nếu còi có dòng lớn hơn giới hạn GPIO, thêm transistor NPN/MOSFET low-side.
- LED dùng điện trở 330 Ω, mức cao = sáng.
- Nút nhấn nối xuống GND, dùng pull-up nội bộ; nhấn = mức 0.
- Bản vẽ dùng ký hiệu nhúng nên mở được mà không cần cài thư viện `Drowsy`. ERC còn cảnh báo thư viện nhúng và `PWR_FLAG`; không ảnh hưởng việc xuất hình. Nếu chuyển sang làm PCB, cần bổ sung `PWR_FLAG`, gán footprint chính xác và chạy lại ERC/DRC.
