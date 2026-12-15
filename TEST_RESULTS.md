> Các kết quả dưới đây là kết quả lịch sử của bản 13/12. Bản bỏ hạn mức bổ sung kiểm thử danh sách hơn 64 KiB và ID phòng/vật phẩm vượt 999.999 trong `tests/run_postgres_tests.py`; chưa xác nhận chạy thực tế.

# Kết quả kiểm thử Auction TCP

Client và server đã biên dịch với AppleClang 21, C++17, OpenSSL 3.6.3 và PostgreSQL 16.14. Bộ kiểm thử PostgreSQL đạt trên cả bản Debug và bản Debug bật AddressSanitizer cùng UndefinedBehaviorSanitizer.

## Chạy lại bộ kiểm thử

Cần có `psql` và một database PostgreSQL dành riêng cho kiểm thử. Tài khoản kết nối phải có quyền tạo schema. Chạy từ thư mục gốc sau khi đặt `TEST_DB_CONN_STR` trong môi trường.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j4
python3 -B tests/run_postgres_tests.py
```

Bộ test dùng schema tạm và đặt thời gian chờ tố giá cùng khoảng cách thông báo xuống 1 giây. Khi chạy bình thường, server mặc định dùng 180 và 30 giây.

## Kết quả tự động

| Tình huống | Kết quả |
|---|---|
| Lệnh bị chia nhỏ, nhiều lệnh cùng gói, sai CRLF, dấu `\|` hoặc sai số tham số | Server ghép và tách lệnh đúng. Cả 14 lệnh đều trả lỗi 400 khi sai số tham số. |
| Đăng ký, đăng nhập và phân quyền | Từ chối mật khẩu sai định dạng, đăng nhập trùng, tham gia hai phòng và tự mua hoặc tố giá món đang bán. |
| Đăng xuất hoặc mất kết nối | Thành viên còn lại nhận sự kiện `LEAVE`. Sau khi mất kết nối, tài khoản đăng nhập lại được từ socket khác. |
| Gửi `LOGIN` và `EXIT` liên tiếp rồi đóng chiều gửi TCP | Client nhận đủ hai phản hồi theo thứ tự, kết thúc bằng `200 OK EXIT` trước khi server đóng kết nối. |
| Tố giá, rút vật phẩm và FIFO | Giá mới đặt lại bộ đếm. Thông báo 3/3 đến trước `ITEM_SOLD`, sau đó đến `ITEM_STARTED` của món kế tiếp. Bỏ qua món đã rút. |
| Mua món cuối cùng | Phòng nhận `ITEM_SOLD` rồi `QUEUE_EMPTY`. |
| Khởi động lại server | Tài khoản, phòng, giá và trạng thái vật phẩm được khôi phục. Đã đối chiếu dữ liệu của 5 bảng và kiểm tra file log. |
| Hai client cùng gửi `BUY_NOW 5` khi món 6 đang chờ | Một lệnh thành công, lệnh còn lại nhận lỗi 409. Món 6 giữ nguyên giá và chưa có người mua sau khi khởi động lại. |
| Gửi `BID` hoặc `BUY_NOW` thiếu ID, sai định dạng ID hoặc dùng ID cũ khi phòng đã chuyển sang món tiếp theo | Server lần lượt trả mã 400, 422 và 409. |
| Gửi liên tiếp `LIST_ROOMS`, `CREATE_ROOM Million` và `LIST_ROOMS` | Nhận đủ 2.001 phòng rồi 2.002 phòng. Phòng mới có ID 1.000.000 và chỉ xuất hiện trong danh sách thứ hai. |
| Khởi động lại với ID phòng lớn | Nạp lại đúng vật phẩm của phòng 1.000.000. Tạo và vào được phòng 2.147.483.647. Server từ chối cấp ID vượt miền `INTEGER` và không bị tràn số. |

## Kiểm tra riêng

- Client C++ giữ nguyên hai khoảng trắng trong `Music  Room`, hiển thị đúng dấu nháy và dấu gạch chéo ngược, nhận `200 OK EXIT` và từ chối phản hồi có mã lạ hoặc tên sai.
- Trên schema cũ, `database/migrate_room_ids.sql` giữ phòng 999.999 và cho phép thêm phòng 1.000.000. Kiểm tra biên ID dùng các ID cách quãng.

## Giới hạn đã biết

`LIST_ITEMS` đưa toàn bộ danh sách vào hàng đợi gửi 64 KiB. Trong thử nghiệm riêng với 250 vật phẩm có mô tả dài 240 ký tự mỗi món, server đóng kết nối khi danh sách vượt giới hạn. Trường hợp này chưa nằm trong bộ kiểm thử tự động.
