# Auction TCP — Bỏ hạn mức tài nguyên

Phiên bản hiện tại giữ `select()` và kiểm tra `FD_SETSIZE`, bỏ trần ID phòng/vật phẩm do ứng dụng đặt, giữ ID 32-bit trong C++ và PostgreSQL, bỏ giới hạn dung lượng hàng đợi gửi và phản hồi 429. Không đặt hạn mức số tài khoản, phòng, vật phẩm hay thành viên. Giả định không cạn RAM, dung lượng lưu trữ hoặc miền ID. Backlog TCP dùng `SOMAXCONN`; ngân sách I/O từng vòng chỉ phục vụ công bằng xử lý, không từ chối dữ liệu. Các quy tắc nghiệp vụ và định dạng thông điệp giữ nguyên.

**Nâng cấp:** Dừng server, sao lưu database cũ, chạy [script bỏ trần ID sáu chữ số](database/migrate_room_ids.sql), biên dịch lại server và client. Với database mới dùng `database/schema.sql`. Các kết quả đối chiếu bên dưới thuộc phiên bản ngày 13/12, không phải kết quả chạy thử phiên bản hiện tại.

## Lịch sử: So sánh bản local với commit ngày 08/12/2026

So sánh bản local ngày **13/12/2026** với commit [`7d4be29` trên GitHub](https://github.com/vhm1605/auction_project/commit/7d4be292606504e383018aeefad5c03c154ecd06) của nhánh `main`.

**Thay đổi quan trọng nhất là cách chọn vật phẩm.** Bản local yêu cầu ID trong cả `BID` và `BUY_NOW`. Nếu phòng đã chuyển sang món tiếp theo, server từ chối lệnh đến muộn. Điều này giúp người mua tránh đặt giá hoặc mua nhầm món khác.

> **Khi nâng cấp**, hãy biên dịch và sử dụng client cùng phiên bản với server. Nếu cơ sở dữ liệu được tạo theo bản 08/12, xem [hướng dẫn nâng cấp PostgreSQL](#nang-cap-postgresql).

## Khác biệt khi sử dụng

| Tình huống                           | GitHub · 08/12                                                                  | Local · 13/12                                                                   |
| -------------------------------------- | -------------------------------------------------------------------------------- | -------------------------------------------------------------------------------- |
| Tố giá 110.000 đồng cho món 1     | `BID 110000`                                                                   | `BID 1 110000`                                                                 |
| Mua ngay món 1                        | `BUY_NOW`                                                                      | `BUY_NOW 1`                                                                    |
| Lệnh đến khi món 2 đã lên đấu | Server xử lý trên món 2 nếu lệnh hợp lệ.                                 | Server trả `409 INVALID_STATE "Active item changed"` và giữ nguyên món 2. |
| ID phòng                              | Từ 1 đến 999.999                                                              | Từ 1 đến 2.147.483.647                                                        |
| ID vật phẩm                          | Từ 1 đến 999.999                                                              | Giữ nguyên                                                                     |
| `LIST_ROOMS`                         | Đưa toàn bộ danh sách vào hàng đợi gửi. Thứ tự ID không cố định. | Gửi dần từng dòng theo ID tăng dần.                                        |
| `LIST_ITEMS`                         | Đưa toàn bộ danh sách vào hàng đợi gửi 64 KiB.                         | Giữ nguyên cách gửi và giới hạn 64 KiB.                                   |

Trong menu local, lấy ID từ thông báo `110 ITEM_STARTED` hoặc trường `ACTIVE=` của `LIST_ITEMS`. Khi dùng chéo client và server giữa hai phiên bản, cả hai lệnh mua và tố giá đều trả `400 INVALID_REQUEST` do sai số tham số.

## Kết quả kiểm thử đối chiếu

Hai phiên bản được biên dịch riêng và chạy qua TCP với các schema PostgreSQL tách biệt. Cả hai đều qua bộ kiểm thử đi kèm. Trong kịch bản chung dùng đúng cú pháp từng bản, **83/83 thông điệp trùng khớp**. Trạng thái vật phẩm, giá bán, lịch sử tố giá và nội dung nhật ký cũng khớp.

Các thử nghiệm riêng dưới đây kiểm tra những tình huống mà kịch bản chung chưa thể hiện hết.

| Tình huống đã thử                                              | GitHub · 08/12                                                 | Local · 13/12                                                                                                                  |
| ------------------------------------------------------------------- | --------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------- |
| Hai người cùng chọn mua món 3 khi món 4 đang chờ            | Cả hai lệnh thành công. Món 3 và 4 đều thành `SOLD`. | Một lệnh thành công, một lệnh nhận lỗi 409. Món 4 vẫn `ACTIVE` và chưa có người mua sau khi khởi động lại. |
| Lệnh tố 110.000 đồng cho món 1 đến sau khi món 2 bắt đầu | Món 2 nhận giá 110.000 đồng.                               | Server trả lỗi 409. Món 2 giữ giá 100.000 đồng và chưa có người tố giá.                                           |
| Liệt kê 2.001 phòng                                              | Server đóng kết nối khi hàng đợi đầy.                  | Client nhận đủ 2.001 phòng theo ID tăng dần.                                                                              |
| Tạo phòng sau ID 999.999 với schema tương ứng                 | `429 LIMIT_REACHED`                                           | Tạo thành công phòng 1.000.000.                                                                                             |
| Gửi `LOGIN` và `EXIT` rồi đóng ngay chiều gửi TCP        | Không nhận được phản hồi trong 5 lần thử.              | Nhận đủ hai phản hồi trong 5 lần thử, kết thúc bằng `200 OK EXIT`.                                                  |
| Liệt kê 250 vật phẩm, mỗi mô tả dài 240 ký tự             | Server đóng kết nối.                                        | Server cũng đóng kết nối do danh sách vượt 64 KiB.                                                                      |

**Thời điểm đếm thành viên trong `LIST_ROOMS` cũng khác nhau.** Bản local chốt số phòng khi nhận lệnh và đọc số thành viên khi tạo từng dòng gửi đi. Khi gửi liên tiếp `LIST_ROOMS` và `JOIN_ROOM 1` trong cùng một lần gửi, bản 08/12 báo 1 thành viên còn bản local báo 2. Phòng tạo sau khi chốt số lượng chỉ xuất hiện ở lần liệt kê tiếp theo.

## Phần giữ nguyên và phần đã rút gọn

Cả hai bản dùng C++17, socket TCP nonblocking, `select()`, PostgreSQL và OpenSSL. Giao thức vẫn có 14 lệnh, 19 mã phản hồi hoặc sự kiện và kết thúc mỗi dòng bằng CRLF.

- Mỗi tài khoản chỉ có một phiên đăng nhập và chỉ được ở một phòng tại một thời điểm. Chỉ chủ phòng được thêm vật phẩm hoặc rút món đang chờ.
- Vật phẩm lên đấu giá tự động theo FIFO. Người bán không được tự tố giá hoặc mua món của mình.
- Mỗi lần tố giá phải tăng ít nhất 10.000 đồng và thấp hơn giá mua ngay. Một lượt tố giá hợp lệ đặt lại ba mốc thông báo về 180, 210 và 240 giây kể từ lượt đó.
- Server lưu giao dịch và trạng thái đấu giá vào PostgreSQL. Sau khi server khởi động lại, người dùng phải đăng nhập và vào phòng lại.

| Mốc so sánh               | Số dòng trong [`src/server.cpp`](src/server.cpp) | Thay đổi chính                                                                                                                                                                       |
| --------------------------- | --------------------------------------------------: | --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Commit 08/12                |                                                 606 | Mốc đối chiếu trên GitHub                                                                                                                                                          |
| Local trước khi rút gọn |                                                 649 | Đã có ID vật phẩm trong lệnh giao dịch, miền ID phòng mở rộng và cơ chế gửi dần `LIST_ROOMS`.                                                                         |
| Local sau khi rút gọn     |                                                 574 | Dùng chung phần kiểm tra phiên, tìm vật phẩm và kết thúc phiên. Tách xử lý lệnh phòng và vật phẩm, bỏ việc sao chép danh sách socket ở mỗi vòng `select()`. |

Đợt rút gọn giảm **75 dòng** so với bản local ban đầu và **32 dòng** so với commit 08/12. Các thay đổi về ID và `LIST_ROOMS` đã có trước đợt rút gọn.

<a id="nang-cap-postgresql"></a>

## Nâng cấp PostgreSQL

Chọn một trong hai trường hợp dưới đây. Biến môi trường `DB_CONN_STR` phải trỏ đến cơ sở dữ liệu cần khởi tạo hoặc nâng cấp.

**Cơ sở dữ liệu mới** dùng [schema hiện tại](database/schema.sql).

```sh
psql -X "$DB_CONN_STR" -v ON_ERROR_STOP=1 -f database/schema.sql
```

**Cơ sở dữ liệu từ các bản trước** còn ràng buộc ID sáu chữ số cho phòng hoặc vật phẩm. Dừng server, sao lưu và chạy [script nâng cấp](database/migrate_room_ids.sql) một lần trước khi khởi động server mới.

```sh
psql -X "$DB_CONN_STR" -v ON_ERROR_STOP=1 -f database/migrate_room_ids.sql
```

Trong thử nghiệm với schema cũ, server local trả `501 STORAGE_FAILED` khi cấp ID 1.000.000. Sau khi nâng cấp, phòng 999.999 vẫn còn và server tạo được phòng 1.000.000. Chạy lại `schema.sql` trên bảng đã tồn tại sẽ không thay thế ràng buộc cũ.

## Chạy lại kiểm thử

Cần CMake từ 3.15, trình biên dịch C++17, OpenSSL, libpq, PostgreSQL, `psql` và Python 3. Đặt `TEST_DB_CONN_STR` trỏ đến **database dành riêng cho kiểm thử** với tài khoản có quyền tạo schema. Chạy từ thư mục gốc của project.

### Bản local

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j4
AUCTION_SERVER_BIN="$PWD/build/auction_server" python3 -B tests/run_postgres_tests.py
```

### Commit ngày 08/12

Chạy trong repository Git có chứa commit `7d4be29`. Các lệnh dưới đây xuất mã nguồn vào thư mục tạm và chạy bộ test đi kèm, giữ nguyên các file local đang chỉnh sửa.

```sh
snapshot=$(mktemp -d "${TMPDIR:-/tmp}/auction-0812.XXXXXXXX")
git archive 7d4be292606504e383018aeefad5c03c154ecd06 | tar -x -C "$snapshot"
cmake -S "$snapshot" -B "$snapshot/build" -DCMAKE_BUILD_TYPE=Debug
cmake --build "$snapshot/build" -j4
AUCTION_SERVER_BIN="$snapshot/build/auction_server" python3 -B "$snapshot/tests/run_postgres_tests.py"
```

Hai bộ test dùng thời gian chờ rút ngắn để kiểm tra thứ tự thông báo. Các phép thử chéo phiên bản và đối chiếu 83 thông điệp được thực hiện riêng.

Xem thêm [thiết kế và tiêu chí chấm điểm](DESIGN.md), [đặc tả giao thức local](PROTOCOL.md), [giao thức ngày 08/12](https://github.com/vhm1605/auction_project/blob/7d4be292606504e383018aeefad5c03c154ecd06/PROTOCOL.md) và [kết quả kiểm thử local](TEST_RESULTS.md).
