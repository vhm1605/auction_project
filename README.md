# Auction TCP

Ứng dụng đấu giá trực tuyến theo mô hình client–server. Nhiều người dùng có thể kết nối đồng thời, tạo và tham gia phòng đấu giá, thêm vật phẩm, tố giá và mua ngay. Server lưu tài khoản, phòng, vật phẩm và lịch sử tố giá trong PostgreSQL; nhật ký hoạt động ghi vào file activity.log.

## 1. Kiến trúc và công nghệ

- C++17, CMake.
- TCP/IPv4 và TCP/IPv6 (dual stack), socket nonblocking, I/O Multiplexing bằng `poll()`. Server xử lý các kết nối trong một vòng lặp sự kiện; mỗi lượt gọi `accept()` tối đa một lần và `recv()`/`send()` tối đa một lần trên mỗi socket sẵn sàng.
- Giao thức ứng dụng dạng văn bản, mỗi thông điệp kết thúc bằng CRLF.
- PostgreSQL (libpq) để lưu trạng thái; OpenSSL (PBKDF2-HMAC-SHA256) để băm mật khẩu.
- Client terminal với menu đánh số, nhận thông báo từ server trong khi người dùng nhập lệnh.

## 2. Chức năng

- Đăng ký, đăng nhập, đăng xuất và quản lý phiên.
- Tạo, liệt kê, tham gia và rời phòng đấu giá.
- Chủ phòng thêm vật phẩm, rút vật phẩm đang chờ.
- Vật phẩm tự động lên đấu giá theo FIFO; mỗi phòng có tối đa một vật phẩm đang đấu.
- Tố giá và mua ngay theo ID vật phẩm. Người bán không được tự tố giá hoặc mua vật phẩm của mình.
- Mức tăng giá tối thiểu 10.000 đồng; giá tố phải thấp hơn giá mua ngay. Giá mua ngay phải cao hơn giá khởi điểm hơn 10.000 đồng để tồn tại ít nhất một mức tố hợp lệ. BUY_NOW áp dụng cho vật phẩm ACTIVE, kể cả khi đã có BID.
- Sau lần tố giá hợp lệ cuối cùng, server gửi thông báo ở giây 180, 210 và 240; kết thúc đấu giá ở thông báo thứ ba. Một lần tố giá hợp lệ mới đặt lại bộ đếm. Khi chưa có người tố giá, vật phẩm tiếp tục chờ.
- Gửi sự kiện đến thành viên trong phòng; khôi phục trạng thái đấu giá sau khi khởi động lại.

**Giả định tài nguyên:** không đặt hạn mức riêng cho số tài khoản, phòng, vật phẩm, thành viên hay dung lượng hàng đợi gửi hoặc độ dài tổng thể của dòng thông điệp. ID dùng số nguyên 32-bit, giả định không cạn miền ID. Danh sách socket động, không đặt hạn mức kết nối trong ứng dụng; vẫn chịu giới hạn tài nguyên hệ điều hành. Giữ kiểm tra định dạng giao thức và quy tắc nghiệp vụ.

## 3. Cấu trúc project

```text
auction_project/
├── Makefile                # Biên dịch cả server và client
├── CMakeLists.txt
├── include/                 # Khai báo cấu trúc dữ liệu, giao thức, hàm hỗ trợ
├── src/                     # Server, mạng, lưu trữ, nhật ký
├── tools/client.cpp         # Client terminal
├── database/schema.sql      # Khởi tạo các bảng PostgreSQL
├── tests/
│   ├── integration_test.py
│   └── run_postgres_tests.py
├── DESIGN.md
└── PROTOCOL.md
```

## 4. Cài đặt và biên dịch

Yêu cầu: hệ điều hành POSIX (Linux/macOS; trên Windows có thể dùng WSL), trình biên dịch C++17, CMake 3.15+, OpenSSL, PostgreSQL và Python 3 để chạy test.

Ví dụ trên Ubuntu/Debian:

```bash
sudo apt update
sudo apt install build-essential cmake libssl-dev libpq-dev postgresql postgresql-client python3
git clone https://github.com/vhm1605/auction_project.git
cd auction_project
make
```

## 5. Khởi tạo PostgreSQL

Khởi động PostgreSQL và tạo tài khoản cùng database dành cho ứng dụng:

```bash
sudo service postgresql start
sudo -u postgres createuser --pwprompt auction_user
sudo -u postgres createdb -O auction_user auction_db
```

Đặt thông tin kết nối và tạo schema. Thay `YOUR_PASSWORD` bằng mật khẩu đã chọn:

```bash
export DB_CONN_STR='host=127.0.0.1 port=5432 dbname=auction_db user=auction_user password=YOUR_PASSWORD'
psql -X "$DB_CONN_STR" -v ON_ERROR_STOP=1 -f database/schema.sql
```

Schema gồm bốn bảng: `users`, `rooms`, `items`, `bids`. Nhật ký hoạt động lưu riêng trong file `activity.log`.

## 6. Chạy ứng dụng

Terminal server:

```bash
./build/auction_server
```

Server mặc định lắng nghe cổng 8080, ghi nối tiếp nhật ký vào `./auction_data/activity.log` theo bốn trường thời gian, hành động, username, chi tiết (phân cách bằng tab). Không ghi mật khẩu.

Có thể chạy với tham số tùy chọn:

```bash
./build/auction_server --port 8080 --data-dir ./auction_data --bid-timeout 180 --notice-gap 30
```

Terminal client (mở nhiều terminal để thử nhiều người dùng):

```bash
./build/auction_client 127.0.0.1 8080
./build/auction_client ::1 8080
./build/auction_client localhost 8080
```

Server lắng nghe trên địa chỉ IPv6 wildcard `::` với `IPV6_V6ONLY=0`, tiếp nhận cả IPv4 và IPv6 trên cùng port. Máy chạy server cần hỗ trợ IPv6 dual stack. Client dùng `getaddrinfo()` để kết nối bằng địa chỉ IPv4, IPv6 hoặc hostname; mặc định vẫn là `127.0.0.1:8080`.

Sử dụng menu để đăng ký, đăng nhập và tham gia đấu giá. Chọn `0` hoặc nhấn Ctrl+D để gửi lệnh `EXIT` và chờ server xác nhận. Username, password, tên phòng, tên vật phẩm và mô tả đều dài 1–1000 ký tự ASCII in được. Username và password không chứa dấu cách. Client chỉ kiểm tra lựa chọn menu và ký tự CR/LF trong trường nhập; server kiểm tra ASCII, độ dài, định dạng dữ liệu và nghiệp vụ của từng lệnh. Khi nhập dữ liệu, nhấn Enter trên trường rỗng để hủy thao tác đang nhập.

Để demo nhanh thời gian kết thúc đấu giá, có thể chạy server với `--bid-timeout 3 --notice-gap 2`.

## 7. Kiểm thử

Tạo một database riêng cho kiểm thử:

```bash
sudo -u postgres createdb -O auction_user auction_test
export TEST_DB_CONN_STR='host=127.0.0.1 port=5432 dbname=auction_test user=auction_user password=YOUR_PASSWORD'
python3 -B tests/run_postgres_tests.py
# Để kiểm thử hơn 1024 kết nối đồng thời (cần đủ file descriptor):
python3 -B tests/run_postgres_tests.py --many-connections
```

Bộ test tạo schema tạm, chạy server thật qua TCP, kiểm tra giao thức, phân quyền, đấu giá, danh sách dữ liệu lớn và khả năng khôi phục trạng thái từ PostgreSQL, sau đó xóa schema tạm.

## 8. Tài liệu

- [DESIGN.md](DESIGN.md): thiết kế hệ thống, luồng xử lý, nghiệp vụ và bảo mật.
- [PROTOCOL.md](PROTOCOL.md): định dạng yêu cầu, phản hồi và sự kiện TCP.
