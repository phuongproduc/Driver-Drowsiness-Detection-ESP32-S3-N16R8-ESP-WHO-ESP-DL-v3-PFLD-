# V5 — kịch bản test khó (góc camera hiện tại)

Ngày soạn: 2026-12-06

Mục tiêu: kiểm tra firmware **v5** trên góc camera mới, gồm cả các tình huống khó, trước khi quyết định giữ v5 hay quay lại v4. Đây không phải huấn luyện/calibration và không phải bằng chứng tổng quát.

## Trạng thái và giới hạn

- Board đang chạy **v5** (rollback candidate). v4 vẫn là bản final đã chấp nhận; ảnh v4 + near-window chưa được flash.
- Giữ nguyên ngưỡng **0.50**. Không đổi ngưỡng, không train/calibrate trên RPi5, CEW, Eyeblink8 hay FL3D.
- Kết quả chỉ đại diện cho **một người, một góc camera, một phiên**. Không dùng để tuyên bố target-domain, production hay tổng quát 36 subject.
- Kết quả v5 chỉ dùng để quyết định v5 có đủ ổn để giữ hay không; không thay thế v4 nếu chưa có dữ liệu mới.

## Trước khi chạy

1. Mở app: `.\desktop\run.ps1` (build rồi chạy `app\bin\Drowsy.exe`).
2. Board online; desktop app đã **Start monitoring**; camera preview hoạt động.
3. Ngồi cách camera khoảng 50 cm, mắt mở, mặt trong khung.
4. Precheck phải đạt: **OBS = OBSERVABLE, PERCLOS ≤ 0.20, coverage ≥ 0.30**. IOD được hiện như số đo tham khảo, không còn là điều kiện đạt/không đạt và app không còn báo "hơi xa / hơi gần".
5. Không nói chuyện; ánh sáng bình thường; tóc không che mắt. Đeo kính chỉ ở các kịch bản có ghi "kính".
6. Mở **Test mode**. Nếu app đã mở trước khi thêm 8 kịch bản v5 mới, đóng rồi mở lại Test mode để nạp lại thư mục `scenarios`.
7. Bấm **Kiểm tra vị trí**; chỉ bấm **Bắt đầu đo** khi dòng precheck chuyển xanh.

## Voice cue

App phát cue ở các bước có đặt cue; câu lệnh chi tiết nằm ở ô chữ trên màn hình.

Các cue đang có:

`bat_dau`, `giu_yen`, `giu_mo`, `nham_5`, `mo_mat`, `lui_lai`, `nhich_lai`, `qua_gan`, `vi_tri_bad`, `vi_tri_ok`, `drain`, `ket_thuc`

Máy này không có TTS tiếng Việt offline, nên chưa thêm câu riêng kiểu "quay trái", "cúi đầu", "che mắt". Các bước đó dùng chữ trên màn hình; voice chỉ nhắc mốc. Nếu cần voice đọc đúng từng câu, phải thêm WAV vào `desktop/app/cues/vi/` và `desktop/app/bin/cues/vi/` trước khi chạy.

## Thứ tự đề xuất

Chạy từng kịch bản theo thứ tự dưới đây. Không dùng **Chạy tất cả** cho lần đầu, vì app chạy theo thứ tự tên file và sẽ gộp cả 4 kịch bản cũ.

| # | Kịch bản | Chuẩn bị | Hành động chính | Đạt khi |
|---|----------|----------|-----------------|---------|
| 1 | `glasses-50cm-open` | Không kính | Mắt mở, nhìn thẳng 30 giây | Không còi; `OBSERVABLE`; PERCLOS ≤ 0.25 |
| 2 | `bare-50cm-closure` | Không kính | Mở 10 giây, nhắm 5 giây, mở 15 giây | Thấy `MICROSLEEP`; còi bật; còi tắt trong 8 giây |
| 3 | `glasses-50cm-open` | Có kính | Mắt mở, nhìn thẳng 30 giây | Không còi; `OBSERVABLE`; PERCLOS ≤ 0.25 |
| 4 | `glasses-50cm-closure` | Có kính | Mở 10 giây, nhắm 5 giây, mở 15 giây | Thấy `MICROSLEEP`; còi bật; còi tắt trong 8 giây |
| 5 | `glasses-20cm-too-close` | Có kính, sát ~20 cm | Giữ 20 cm; nhắm 5 giây | `TOO_CLOSE`; PERCLOS = 0; không còi |
| 6 | `v5-01-yaw-scan` | Không kính | Quay trái 45°, giữa, phải 45°, giữa | Không còi; xem `yaw`, `iod`; ưu tiên `AWAKE`/`UNRELIABLE` |
| 7 | `v5-02-nod-down` | Không kính | Cúi đầu 25° ba lần, mắt mở | Không còi; xem `nod`; không có `DROWSY`/`MICROSLEEP` giả |
| 8 | `v5-03-one-eye-cover` | Không kính | Che mắt trái 5 giây, mắt phải mở | Không còi; xem `pl`/`pr`, `obs`; không lấy PERCLOS từ một mắt |
| 9 | `v5-04-edge-face` | Không kính | Đưa mặt sang mép trái/phải khung | Không còi; xem `obs`/`iod`; nếu `FACE_LOST` kéo dài thì ghi lại |
| 10 | `v5-05-backlight` | Bắt đầu đủ sáng | Bật ngược sáng sau 5 giây, giữ 20 giây | Không còi; được phép `UNRELIABLE`/`FACE_LOST`; không được coi là mắt nhắm |
| 11 | `v5-06-low-light` | Bắt đầu đủ sáng | Giảm đèn sau 5 giây, giữ 20 giây | Không còi; được phép `UNRELIABLE`/`FACE_LOST`; không được coi là mắt nhắm |
| 12 | `v5-07-yawn` | Không kính | Ngáp 3 lần, mắt vẫn mở | Không còi; `yawns` tăng so với đầu bài; `mar` có đỉnh |
| 13 | `v5-08-glasses-yaw` | Có kính | Quay trái 45°, giữa, phải 45°, giữa | Không còi; xem `yaw`, `iod`, `obs`; đây là điểm yếu kính + góc nghiêng |

Nếu bấm **Chạy tất cả**, thứ tự thực tế là: `bare-50cm-closure`, `glasses-20cm-too-close`, `glasses-50cm-closure`, `glasses-50cm-open`, rồi `v5-01` đến `v5-08`. Batch sẽ dừng ở precheck nếu bạn chưa về đúng vị trí/ánh sáng cho bài kế tiếp.

## Đọc kết quả

Mỗi lần chạy tạo một thư mục trong `output/`, gồm:

- `result.json` / `summary.txt`: pass/fail và lý do.
- `telemetry.csv`: `st`, `obs`, `perclos`, `coverage`, `iod`, `pl`, `pr`, `mar`, `yawns`, `yawns60`, `alarm`, `nod`, `yaw`.
- `events.csv`: mốc bắt đầu/kết thúc, `step`, `alarm_on`, `alarm_off`.
- `report.html`, `video.avi`: xem lại bằng mắt; video là best-effort.

Lưu ý: pass/fail của app chỉ kiểm tra "có thấy một trong các trạng thái mong đợi" và "còi có/không", không kiểm tra từng pha. Vì vậy phải mở `telemetry.csv`/`events.csv` để xem hành vi trong từng bước.

- Kịch bản không còi: không được có `alarm_on`; không được có `DROWSY`/`MICROSLEEP` giả; PERCLOS cao nhất ≤ 0.30.
- Kịch bản nhắm mắt: phải có `MICROSLEEP`, `alarm_on`, rồi `alarm_off` trong 8 giây.
- Close guard 20 cm: phải giữ `TOO_CLOSE`, PERCLOS = 0, không còi.
- Ngáp: `yawns` phải tăng so với đầu bài (hoặc `yawns60` > 0); nếu `mar`/`yawns` không đổi, ghi lại.
- Gật đầu: `nod` phải thay đổi; nếu `nod` null/không đổi, ghi lại.
- Quay đầu: `yaw` phải đổi dấu; nếu `OBSERVABLE` mất kéo dài, ghi lại.
- Che một mắt: `pl`/`pr` lệch nhau; `obs` có thể là `EYES_HIDDEN`; `st` có thể là `UNRELIABLE`; không còi.
- Ngược sáng/thiếu sáng: `obs` có thể là `FACE_LOST`/`EYES_HIDDEN`; `st` có thể là `UNRELIABLE`; điều bắt buộc là không còi và không kết luận mắt nhắm khi không thấy mắt.

## Nếu fail

1. Không sửa code, không đổi ngưỡng 0.50 dựa trên một frame.
2. Giữ nguyên thư mục `output/...` của lần chạy.
3. Nếu `face=0` hoặc mất dấu, lấy `/frame` và `/snapshot`, lưu vào `preview/`; lấy mẫu `faces` 10–15 giây trước khi kết luận.
4. Ghi rõ đang ở bước/mark nào, `obs`, `st`, `perclos`, `iod`, `alarm`.
5. Nếu precheck không đạt với kính/ngược sáng/thiếu sáng, ghi đó là một phát hiện; không cố bắt đầu bằng cách nới precheck.

## Sau khi chạy

- Tổng hợp pass/fail và các lỗi thật (false alarm, bỏ sót nhắm mắt, mất dấu kéo dài).
- Không kết luận v5 "ổn" chỉ vì các bài pass; đây là một người/một góc.
- Quyết định v5 hay v4 dựa trên kết quả + dữ liệu target-domain hiện có; không dùng FL3D test split để chọn.
