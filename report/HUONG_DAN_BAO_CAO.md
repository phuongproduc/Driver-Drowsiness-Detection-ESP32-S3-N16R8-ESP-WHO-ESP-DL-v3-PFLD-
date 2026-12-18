# Hướng dẫn báo cáo ĐATN

Thư mục này là bản dựng báo cáo từ khung `DATN_NCKH_template_latex(1)`, dùng bìa chuyển từ `mau_1`. Bìa đã bỏ ô SBD và đổi tên môn học thành **ĐỒ ÁN TỐT NGHIỆP**; thông tin sinh viên, giảng viên lấy theo mẫu `mau_1`.

## 1. Trạng thái hiện tại

- Đã có cấu trúc: bìa, lời cam đoan, lời cảm ơn, mục lục, danh mục từ viết tắt, danh mục ký hiệu, giới thiệu chung, ba chương, kết luận, tài liệu tham khảo.
- Nội dung các chương đã có phần prose chính và các bảng số liệu cốt lõi, nhưng vẫn là **bản khung để rà soát**. Các mục có thể viết dài thêm, bổ sung dẫn chứng và hình ảnh.
- Các sơ đồ hệ thống, sơ đồ nguyên lý, ảnh giao diện và ảnh thực nghiệm đang là **khung giữ chỗ màu xám**. Không có sơ đồ nào do AI vẽ bằng LaTeX.
- Ảnh dataset và một số ảnh chụp từ thiết bị đã được dùng thật, lấy từ `data/` và `preview/`.
- Mục “Công trình công bố” đã được comment trong `main.tex`. Nếu có bài báo liên quan, mở lại phần này và điền vào `Chapters/publication.tex`.

## 2. Cách biên dịch

Trên Overleaf hoặc máy có TeX:

1. Upload cả thư mục `BAO_CAO_DATN`.
2. Chọn `main.tex` làm tệp chính.
3. Chọn compiler **pdfLaTeX** (khung dùng `vntex`).
4. Chạy lần lượt: pdfLaTeX → BibTeX → pdfLaTeX → pdfLaTeX.

Máy hiện tại không thấy `pdflatex`, `xelatex` hay `latexmk` trong PATH, nên bản này chưa được biên dịch tại chỗ. Nếu Overleaf báo thiếu `IEEEtran`, `vntex`, `algorithm2e` hoặc `mhchem`, cài gói tương ứng hoặc báo lại để đổi sang gói có sẵn.

## 3. Thông tin cần sửa trên bìa

Mở `Chapters/Bia.tex` và kiểm tra:

- Loại báo cáo: hiện là **ĐỒ ÁN TỐT NGHIỆP**.
- Tên đề tài: **XÂY DỰNG HỆ THỐNG PHÁT HIỆN BUỒN NGỦ THỜI GIAN THỰC TRÊN NỀN TẢNG ESP32-S3**.
- Sinh viên: Bùi Đức Luân; MSSV: 23011767; lớp: ĐTVT-2.
- Giảng viên hướng dẫn: ThS. Đào Tô Hiệu; khoa: Điện – Điện tử.
- Ngày tháng: đang để `tháng ... năm 2026`; điền tháng bảo vệ.
- Nếu bìa cần thêm “Ngành/Chuyên ngành”, sửa trực tiếp trong `Bia.tex`.

## 4. Ảnh đã dùng thật

Các ảnh này đã có trong `Figures/` và đang được chèn trong báo cáo:

| Tệp | Nguồn | Dùng ở | Nội dung |
|---|---|---|---|
| `dataset_audit.png` | `data/audit_sheet.png` | 3.2 | Một phần mẫu mắt MRL và tự thu |
| `device_frame.jpg` | `preview/dump_frame.jpg` | 2.3 | Khung hình VGA từ OV5640 |
| `eye_boxes_overlay.png` | `preview/eye_boxes_overlay.png` | 2.3 | Hộp mặt, hai vùng mắt, điểm mốc |
| `eye_open.jpg` | `preview/pair_open.jpg` | 2.4 | Mắt mở từ camera |
| `eye_closed.jpg` | `preview/pair_shut.jpg` | 2.4 | Mắt nhắm từ camera |
| `eye_patches.png` | `preview/eye_patches.png` | 2.4 | Các mẫu mắt 32×32 |
| `LOGOTRUONG.jpg` | `mau_1/LOGOTRUONG.jpg` | Bìa | Logo trường |

Không cần thay các ảnh này, trừ khi muốn dùng ảnh mới cùng nội dung. Nếu thay, giữ nguyên tên tệp để không phải sửa LaTeX.

## 5. Ảnh cần bổ sung

Mỗi dòng dưới đây tương ứng một lệnh `\placeholderfig` trong chương. Cách thay được mô tả ở mục 6.

| Nhãn | Mục | Tên tệp gợi ý | Nội dung | Bắt buộc |
|---|---|---|---|---|
| `he_thong_tong_the` | 2.1 | `Figures/he_thong_tong_the.png` | Sơ đồ khối tổng thể: camera → ESP32-S3 → xử lý → cảnh báo; các kênh UDP/TCP/MQTT/HTTP → app/máy chủ | Có |
| `so_do_nguyen_ly` | 2.2 | `Figures/so_do_nguyen_ly.png` | Sơ đồ nguyên lý phần cứng, ghi rõ GPIO, nguồn, còi, LED, nút | Có |
| `board_thuc_te` | 2.2 | `Figures/board_thuc_te.jpg` | Ảnh board ESP32-S3 + OV5640 trên mô hình | Có |
| `quy_trinh_xu_ly` | 2.3 | `Figures/quy_trinh_xu_ly.png` | Pipeline một frame, ghi tần số từng khối | Có |
| `kien_truc_ocec` | 2.4 | `Figures/kien_truc_ocec.png` | Sơ đồ kiến trúc mô hình OCEC 32×32, từ đầu vào đến logit | Có |
| `thuc_te_mat_mo` | 3.5.1 | `Figures/thuc_te_mat_mo.jpg` | Phiên mắt mở, trạng thái AWAKE, không còi | Có |
| `thuc_te_mat_nham` | 3.5.1 | `Figures/thuc_te_mat_nham.jpg` | Phiên nhắm mắt, MICROSLEEP, còi/đèn đỏ | Có |
| `thuc_te_ngap` | 3.5.1 | `Figures/thuc_te_ngap.jpg` | Phiên ngáp, bộ đếm ngáp = 1 | Có |
| `thuc_te_khoang_cach` | 3.5.3 | `Figures/thuc_te_khoang_cach.jpg` | Người ngồi đúng 50–60 cm, camera ngang tầm mắt | Có |
| `thuc_te_kinh` | 3.5.3 | `Figures/thuc_te_kinh.jpg` | Phiên đeo kính, đủ sáng/thiếu sáng nếu có | Nên có |
| `thuc_te_qua_gan` | 3.5.3 | `Figures/thuc_te_qua_gan.jpg` | Minh họa tiến quá gần (~20 cm) | Nên có |
| `app_main` | 3.6 | `Figures/app_main.png` | Cửa sổ chính: dải trạng thái, bốn thẻ kênh, banner, tab | Có |
| `app_live` | 3.6 | `Figures/app_live.png` | Tab Live | Có |
| `app_camera` | 3.6 | `Figures/app_camera.png` | Tab Camera có overlay | Có |
| `app_perclos` | 3.6 | `Figures/app_perclos.png` | Tab PERCLOS | Có |
| `app_events` | 3.6 | `Figures/app_events.png` | Tab Events | Có |
| `app_tcp` | 3.6 | `Figures/app_tcp.png` | Tab TCP sessions | Có |
| `app_mqtt` | 3.6 | `Figures/app_mqtt.png` | Tab MQTT | Có |
| `app_http` | 3.6 | `Figures/app_http.png` | Tab Device HTTP | Có |
| `app_log` | 3.6 | `Figures/app_log.png` | Tab Protocol log | Có |

Gợi ý khi chụp:

- Chụp đủ cửa sổ, không cắt mất banner trạng thái và thanh tab.
- Với tab Camera, bật `Overlay` để thấy hộp mặt, vùng mắt, 68 điểm và trục tư thế.
- Với ảnh thực nghiệm, nên có cả ảnh màn hình app và ảnh chụp mô hình thực tế; che hoặc tránh thông tin nhận dạng không cần thiết.
- Ảnh sơ đồ nguyên lý và sơ đồ hệ thống nên do sinh viên tự vẽ bằng công cụ quen dùng (Visio, draw.io, Altium, PowerPoint…), không dùng sơ đồ do AI sinh.

## 6. Cách thay một khung giữ chỗ bằng ảnh thật

Trong chương, tìm lệnh có dạng:

```latex
\placeholderfig{app_main}{Ảnh chụp cửa sổ chính của ứng dụng desktop}{...}
```

Thay toàn bộ lệnh bằng:

```latex
\begin{figure}[H]
\centering
\includegraphics[width=0.85\linewidth]{Figures/app_main.png}
\caption{Ảnh chụp cửa sổ chính của ứng dụng desktop}
\label{fig:app_main}
\end{figure}
```

Giữ nguyên `label` để các chỗ `\ref{fig:...}` trong bài vẫn trỏ đúng. Nếu ảnh quá to, đổi `0.85\linewidth` thành `0.7\linewidth` hoặc `0.6\linewidth`.

## 7. Quy ước trình bày

- Không đặt dấu chấm ở đầu dòng. Bản khung hạn chế dùng gạch đầu dòng dạng dấu chấm; các ý được viết thành câu hoặc dùng bảng.
- Không dùng dấu ba chấm ở đầu dòng hoặc để câu cụt.
- Viết câu đầy đủ, thống nhất cách gọi: “người lái”, “người vận hành”, “thiết bị”, “board”, “ứng dụng desktop”.
- Số liệu phải khớp với bảng và với log; nếu thêm số mới, ghi rõ đo ở đâu, ngày nào.
- Phân biệt rõ **đo được**, **suy ra từ log** và **chưa kiểm chứng**. Các mục 3.5.3 và 3.7 đã làm việc này; giữ nguyên cách phân biệt khi viết tiếp.
- Không biến ảnh xem trước thành bằng chứng đo: ảnh chỉ hiển thị, không ghi ra đĩa, không ghi âm, không ghi video.
- Không tuyên bố tốc độ xem trước cao hơn tốc độ khung hình thực của thiết bị.

## 8. Tài liệu tham khảo

`references.bib` hiện có 13 mục nền (WHO, khảo sát phương pháp, PERCLOS, MRL, CEW, PFLD, MediaPipe, lượng tử hóa, ESP32-S3, ESP-DL, OpenCV, MQTT). Khi viết đầy đủ, bổ sung thêm tài liệu cho từng nhận định, đặc biệt ở Chương 1. Chạy BibTeX sau khi thêm để danh mục cập nhật.

## 9. Việc nên làm tiếp

1. Điền thông tin bìa và ngày bảo vệ.
2. Bổ sung ảnh theo bảng ở mục 5, bắt đầu từ sơ đồ hệ thống, sơ đồ nguyên lý và ảnh app.
3. Đọc lại Chương 1–3 để mở rộng các đoạn còn ngắn, thêm dẫn chứng và bảng biểu.
4. Bổ sung tài liệu tham khảo.
5. Biên dịch, kiểm tra mục lục, danh mục hình, danh mục bảng và số trang.
