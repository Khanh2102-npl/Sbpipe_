# sbpipe — Linux Character Device Driver

Bài tập lớn môn **Lập trình điều khiển thiết bị**, học kỳ I năm học 2026–2027.

SBPIPE là Linux Character Device Driver được phát triển bằng C, triển khai cơ chế trao đổi dữ liệu giữa các tiến trình thông qua hai thiết bị ký tự `/dev/sbpipe0` và `/dev/sbpipe1`.

Driver sử dụng bộ đệm FIFO có dung lượng giới hạn, cơ chế đồng bộ hóa bằng mutex và hàng đợi chờ đọc/ghi. Driver hỗ trợ các thao tác đọc, ghi, chế độ không chặn (`O_NONBLOCK`) và cơ chế thông báo trạng thái I/O thông qua `poll()`.

Dự án đồng thời xây dựng một phiên bản driver cố ý chứa lỗi (`sbpipe_buggy.ko`) nhằm kiểm tra khả năng phát hiện lỗi đồng bộ hóa thông qua bộ kiểm thử tự động.

## Cấu trúc project

| Đường dẫn | Nội dung |
|---|---|
| [driver/](driver/) | Chứa `sbpipe.c` — driver chính; `sbpipe_buggy.c` — phiên bản driver có lỗi; `Makefile` — biên dịch các kernel module. |
| [tests/](tests/) | Chứa `test_suite.c` kiểm thử chức năng, `test_stress.c` kiểm thử đồng thời bằng pthread và `test_common.h` chứa các định nghĩa dùng chung. |
| [scripts/qemu.sh](scripts/qemu.sh) | Script chuẩn bị môi trường, build các thành phần và khởi chạy QEMU. |
| [scripts/run_tests.sh](scripts/run_tests.sh) | Script điều phối các bài kiểm thử, nạp/gỡ module và kiểm tra kernel log. |
| [logs/](logs/) | Lưu kết quả build, kết quả kiểm thử, kernel messages và log kiểm thử driver lỗi. |

## Môi trường phát triển và kiểm thử

Dự án được phát triển trên Ubuntu Server chạy trong VirtualBox. Môi trường kiểm thử sử dụng kiến trúc x86-64.

| Thành phần | Môi trường |
|---|---|
| Hệ điều hành máy chính | Ubuntu Server |
| Kiến trúc | x86_64 |
| Kernel máy chính | Linux 7.0.0-44-generic |
| Compiler | GCC |
| Build system | GNU Make / Kbuild |
| Ngôn ngữ | C, Shell Script |
| Kiểm thử đồng thời | POSIX pthread |
| Môi trường ảo hóa kiểm thử | QEMU |
| Root filesystem dự kiến | BusyBox initramfs |

Các công cụ cần thiết gồm GCC, GNU Make, Linux kernel headers tương ứng, QEMU, CPIO, gzip và BusyBox.

## Biên dịch driver

Thực hiện từ thư mục gốc của project:

```bash
cd ~/sbpipe_project
```

Biên dịch hai kernel module:

```bash
make -C driver
```

Sau khi biên dịch thành công, các file module được tạo trong thư mục `driver/`:

```text
driver/
├── sbpipe.ko
└── sbpipe_buggy.ko
```

Kết quả biên dịch được lưu tại:

```text
logs/build.log
```

Xóa các file đã biên dịch:

```bash
make -C driver clean
```

## Biên dịch chương trình kiểm thử

Hai chương trình userspace được biên dịch từ source code trong thư mục `tests/`.

```bash
cd ~/sbpipe_project

gcc -std=gnu11 -O2 -Wall -Wextra -Werror -pthread \
    -Itests tests/test_suite.c -o tests/test_suite

gcc -std=gnu11 -O2 -Wall -Wextra -Werror -pthread \
    -Itests tests/test_stress.c -o tests/test_stress
```

Nếu đóng gói các chương trình vào initramfs tối giản, cần biên dịch bản static để không phụ thuộc các thư viện động của hệ điều hành host:

```bash
gcc -static -std=gnu11 -O2 -Wall -Wextra -Werror -pthread \
    -Itests tests/test_suite.c -o tests/test_suite

gcc -static -std=gnu11 -O2 -Wall -Wextra -Werror -pthread \
    -Itests tests/test_stress.c -o tests/test_stress
```

## Chạy kiểm thử

### Kiểm thử trực tiếp trên Ubuntu

Từ thư mục gốc:

```bash
cd ~/sbpipe_project
```

Cấp quyền thực thi cho script:

```bash
chmod +x scripts/run_tests.sh
```

Chạy bộ kiểm thử với quyền root:

```bash
sudo ./scripts/run_tests.sh
```

Script thực hiện kiểm tra môi trường, nạp driver, chạy các bài kiểm thử chức năng, stress test, kiểm tra driver lỗi và tổng hợp kết quả.

### Kiểm thử trong QEMU

QEMU được sử dụng để tạo môi trường Linux khách độc lập, phục vụ việc nạp/gỡ kernel module và kiểm thử mà không tác động trực tiếp đến kernel của máy chính.

Script `scripts/qemu.sh` đảm nhiệm việc chuẩn bị môi trường và khởi chạy QEMU. Bên trong guest, `scripts/run_tests.sh` thực hiện các bài kiểm thử với quyền root.

Mục tiêu của việc sử dụng QEMU:

- Cô lập quá trình kiểm thử kernel module.
- Tạo môi trường có thể khởi động lại.
- Kiểm tra vòng đời nạp và gỡ module.
- Thu thập kết quả kiểm thử và kernel messages.
- Hạn chế ảnh hưởng đến hệ điều hành máy chính.

**Lưu ý:** Cần sử dụng đúng phiên bản kernel, kernel headers và compiler tương thích với module được nạp trong guest.

## Các bài kiểm thử

Bộ kiểm thử gồm 20 test case, từ TC01 đến TC20.

| Nhóm | Nội dung |
|---|---|
| TC01–TC02 | Kiểm tra môi trường và khả năng nạp driver. |
| TC03–TC04 | Kiểm tra thao tác FIFO và luồng dữ liệu. |
| TC05–TC14 | Kiểm tra đọc/ghi, blocking, non-blocking, EOF, ghi nguyên khối, xử lý lỗi và `poll()`. |
| TC15–TC16 | Kiểm tra vòng đời file và tính độc lập giữa hai thiết bị. |
| TC17 | Kiểm thử đồng thời với nhiều writers và readers. |
| TC18 | Kiểm tra khả năng phát hiện lỗi bằng driver có chủ đích chứa lỗi. |
| TC19 | Kiểm tra các giá trị tham số `capacity`. |
| TC20 | Kiểm tra giải phóng tài nguyên và kernel messages. |

### TC17 — Stress Test

TC17 kiểm tra khả năng hoạt động đồng thời của driver khi có nhiều tiến trình đọc và ghi.

Cấu hình kiểm thử:

- 4 writers.
- 4 readers.
- Thời gian chạy 60 giây.
- Kích thước bản ghi 64 byte.

Kết quả của lần chạy đã ghi nhận:

| Thông số | Kết quả |
|---|---:|
| Writers | 4 |
| Readers | 4 |
| Thời gian | 60,01 giây |
| Bản ghi đã ghi | 3.707.841 |
| Bản ghi đã đọc | 3.707.841 |
| Tổng dữ liệu | 237.301.824 byte |

Kết quả: **PASS** — số bản ghi ghi và đọc bằng nhau trong lần chạy này.

### TC18 — Buggy Driver Test

TC18 sử dụng `sbpipe_buggy.ko` để kiểm tra khả năng phát hiện lỗi trong quá trình đồng bộ hóa.

Quy trình:

1. Nạp phiên bản driver có lỗi.
2. Chạy TC05 trên driver lỗi.
3. Ghi nhận kết quả kiểm thử.
4. Gỡ driver lỗi.
5. Nạp lại driver bình thường.
6. Chạy lại TC05 để đối chứng.

Trong lần kiểm thử đã ghi nhận, driver lỗi khiến TC05 thất bại với `errno=11 (EAGAIN)`, trong khi driver bình thường vượt qua TC05.

Kết quả: **PASS TC18** — phát hiện được sự khác biệt giữa driver lỗi và driver bình thường.

### TC19 — Capacity Test

TC19 kiểm tra tham số `capacity` khi nạp module.

Các giá trị không hợp lệ:

- `0`
- `63`

Các giá trị hợp lệ đã kiểm tra:

- `64`
- `65`
- `127`
- `4093`
- `4096`

Mục tiêu là đảm bảo driver từ chối dung lượng không hợp lệ và chấp nhận các giá trị hợp lệ.

### TC20 — Kernel Log Test

TC20 thực hiện kiểm tra sau khi kết thúc các bài kiểm thử:

- Gỡ các kernel module.
- Kiểm tra thiết bị đã được giải phóng.
- Thu thập kernel messages.
- Kiểm tra các dấu hiệu lỗi như `BUG`, `Oops`, `WARNING`, `KASAN` và `general protection fault`.

## Kết quả và hệ thống log

Các kết quả kiểm thử được lưu trong thư mục `logs/`.

| File | Nội dung |
|---|---|
| [build.log](logs/build.log) | Kết quả biên dịch kernel module. |
| [final_test_run.log](logs/final_test_run.log) | Kết quả chi tiết TC01–TC20 và tổng kết bộ kiểm thử. |
| [final_dmesg_run.log](logs/final_dmesg_run.log) | Kernel messages trong quá trình kiểm thử. |
| [buggy_run.log](logs/buggy_run.log) | Kết quả kiểm thử TC05 trên driver có lỗi. |
| [normal_run.log](logs/normal_run.log) | Kết quả kiểm thử TC05 trên driver bình thường. |

Kết quả lần chạy trực tiếp trên Ubuntu host đã ghi nhận:

```text
PASS TC17
PASS TC18
PASS TC19
PASS TC20

SUMMARY: 20/20 PASS, 0/20 FAIL
```

TC17 hoàn thành stress test trong khoảng 60 giây. TC18 phát hiện được lỗi trên driver có chủ đích và xác nhận driver bình thường vượt qua bài kiểm thử đối chứng.

**Lưu ý:** Kết quả 20/20 ở trên là kết quả đã ghi nhận trên Ubuntu host, không được xem là bằng chứng cho một lần chạy QEMU nếu chưa có log tương ứng từ guest.

## Mục tiêu đạt được

Dự án hướng đến việc xây dựng một Linux Character Device Driver đáp ứng các yêu cầu:

- Quản lý hai thiết bị ký tự độc lập.
- Tổ chức dữ liệu theo cơ chế FIFO.
- Đồng bộ hóa an toàn giữa nhiều tiến trình.
- Hỗ trợ blocking, non-blocking và `poll()`.
- Đảm bảo tính toàn vẹn dữ liệu khi đọc/ghi đồng thời.
- Xử lý đúng EOF và vòng đời của thiết bị.
- Kiểm tra khả năng phát hiện lỗi thông qua phiên bản driver có chủ đích chứa lỗi.
- Đánh giá độ ổn định bằng bộ kiểm thử chức năng và stress test.

---

**Project:** SBPIPE — Linux Character Device Driver  
**Platform:** Ubuntu Server / QEMU  
**Architecture:** x86_64  
**Language:** C / Shell Script