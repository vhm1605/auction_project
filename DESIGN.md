# Phân tích thiết kế - Đồ án Auction TCP

## 1. Đối chiếu theo 8 bài giảng

| Bài | Kiến thức giảng dạy liên quan | Cách áp dụng trong project |
|---|---|---|
| Lec01 - Network Programming / C review | cấu trúc dữ liệu, điều kiện, vòng lặp, hàm, I/O, linked list | struct `User/Room/Item/Client`, hàm tách phần việc, vòng lặp xử lý client |
| Lec02 - Internet Protocol and Services | TCP/UDP, ứng dụng mạng, giao thức ứng dụng | app sử dụng TCP reliable byte stream, định nghĩa request/reply/event |
| Lec03 - Socket API Introduction | stream sockets, `sockaddr_in`, socket address | `AF_INET`, `SOCK_STREAM`, `htons()`, `inet_pton()` |
| Lec04 - Elementary Sockets | `socket`, `bind`, `listen`, `accept`, `connect`, `send`, `recv`, thiết kế protocol | server/client TCP theo đúng chuỗi API; protocol text line |
| Lec05 - Concurrent TCP Server | blocking/nonblocking, concurrent server, thread per client | server phục vụ đồng thời nhiều client bằng một vòng lặp `poll()` đơn luồng, không tạo thread riêng cho từng client |
| Lec06 - I/O Multiplexing Server | `poll()`, `pollfd`, `events`, `revents`, `POLLIN`, `POLLOUT` | theo dõi listening socket và nhiều client; lắng nghe cả sự kiện writable |
| Lec07 - Advanced I/O | nonblocking I/O, `fcntl`, `EAGAIN` | listening socket và các socket client phía server dùng nonblocking I/O; `send_to()` giữ tiến độ gửi khi gặp `EAGAIN`/`EWOULDBLOCK` |
| Lec08 - Broadcasting & Multicasting | phân biệt broadcast UDP so với TCP | **không dùng UDP `SO_BROADCAST` cho phiên đấu TCP**; thay bằng application-level fan-out đến thành viên trong phòng |

Server sử dụng I/O Multiplexing bằng `poll()` và socket nonblocking. Client chạy trên terminal. PostgreSQL lưu dữ liệu bền vững; OpenSSL PBKDF2 và `RAND_bytes` bảo vệ mật khẩu lưu trữ.

## 2. Mô hình hệ thống

```text
  Client A (owner)       Client B (bidder)        Client C (bidder)
       |                       |                        |
       +----------- TCP ------+------------------------+
                               |
             +----------------------------------+
             | C++ server: poll() event loop    |
             | listen_fd + multiple client_fds |
             | - parse protocol lines          |
             | - session authentication        |
             | - rooms and item FIFO queue     |
             | - bid/instant buy rules         |
             | - monotonic auction timer       |
             | - application-level broadcast   |
             +----------------------------------+
                         |               |
              PostgreSQL       activity.log
        users/rooms/items/bids  (nhật ký hoạt động)
```

Mỗi tài khoản chỉ có một phiên đăng nhập và chỉ được tham gia một phòng tại một thời điểm. `session_user()` dùng `find()` để tra tài khoản và kiểm tra socket có khớp với phiên đăng nhập hay không. Khi người dùng đăng xuất hoặc mất kết nối TCP, `end_session()` đưa người dùng ra khỏi phòng và giải phóng phiên.

Server xử lý lần lượt các lệnh trong một vòng lặp sự kiện. Chỉ vòng lặp này được thay đổi giá và trạng thái vật phẩm, kể cả khi nhiều client gửi `BID` cùng lúc.

### Luồng `recv`/`send`

```text
TCP bytes -> recv(fd, buf, 4096) -> append characters to input_line
                              | find '\n'
                              v
                    parse command + validation
                              v
                      business rule + state
                              v
                  queue replies and events per fd
                              v
                       poll(POLLOUT)
                              v
                   send(fd, partial bytes, MSG_NOSIGNAL)
```

Dòng thông điệp không có giới hạn độ dài riêng; `std::string` tích lũy dữ liệu qua nhiều lần `recv()` cho tới CRLF. Hàng đợi gửi của mỗi client tự mở rộng theo dữ liệu, không đặt hạn mức dung lượng. Với `LIST_ROOMS`, server đưa số phòng và từng dòng dữ liệu phòng vào cùng hàng đợi gửi theo ID tăng dần. Phòng tạo sau thời điểm xử lý lệnh sẽ xuất hiện trong lần liệt kê tiếp theo.

Server không đặt hạn mức riêng cho số phòng, vật phẩm hay tài khoản. ID phòng và vật phẩm vẫn dùng `int` 32-bit / PostgreSQL `INTEGER`; giả định không cạn miền ID. Danh sách `vector<pollfd>` tự mở rộng, không đặt giới hạn số kết nối trong ứng dụng. Mỗi người chỉ được ở một phòng tại một thời điểm.

## 3. Trạng thái vật phẩm và thời gian

```text
           ADD_ITEM
              |
              v
           QUEUED ---- WITHDRAW_ITEM ----> WITHDRAWN
              |
        auto next
              |
              v
           ACTIVE ---- BUY_NOW ------> SOLD (instant)
              |
             BID
              |
         wait 180 seconds
              |
         NOTICE 1 at t+180
              |
         NOTICE 2 at t+210
              |
         NOTICE 3 at t+240
              |
              v
           SOLD (highest bid)
```

*BID mới ở bất kỳ mốc nào trước khi bán* sẽ đặt lại timer 180 giây và số thông báo về 0. Server sử dụng `steady_clock` để đo thời gian, không dựa vào việc chỉnh đồng hồ hệ thống. Nếu chưa có BID thì vật phẩm ACTIVE không tự kết thúc (đề bài chỉ đặt điều kiện kết thúc dựa trên lần BID gần nhất).

Server kiểm tra ID trong `BID item_id amount` và `BUY_NOW item_id` với vật phẩm đang đấu trong phòng trước khi ghi giao dịch. Nếu Carol và Bob cùng gửi `BUY_NOW 4`, lệnh xử lý trước sẽ mua món 4. Khi món 5 đã lên đấu, lệnh còn lại nhận `409 INVALID_STATE "Active item changed"`. Lệnh `BID 4 110000` đến muộn cũng bị từ chối. Món 5 giữ nguyên giá và chưa có người mua.

Nếu cả hai cùng tố giá cho một vật phẩm đang đấu, server xử lý lần lượt. Giá sau phải cao hơn giá hiện tại ít nhất 10.000 đồng và thấp hơn giá mua ngay. Giá mua ngay cố định và phải cao hơn giá khởi điểm hơn 10.000 đồng để có ít nhất một mức tố hợp lệ. BUY_NOW áp dụng cho vật phẩm ACTIVE; muốn trả giá mua ngay thì dùng BUY_NOW thay cho BID. Đây là quy ước cho phần đề không quy định rõ. Timer của phòng được kiểm tra trước khi xử lý BID/BUY_NOW.

## 4. Yêu cầu secure coding

| Nội dung | Cách phòng tránh trong code |
|---|---|
| **Text-oriented protocol** | Mỗi lệnh kết thúc bằng CRLF. Các trường cách nhau bằng dấu cách. Username, password, tên phòng, tên vật phẩm và mô tả dài 1–1000 ký tự ASCII in được; username và password không chứa dấu cách. Client chỉ kiểm tra lựa chọn menu và CR/LF trong trường nhập; server kiểm tra ASCII và nội dung sau khi phân tích lệnh. Client kiểm tra ASCII của phản hồi trước khi hiển thị. PostgreSQL áp dụng cùng ràng buộc cho các trường văn bản được lưu. |
| **Buffer overflow** | `std::string` tự mở rộng để ghép dòng; kiểm tra cú pháp và định dạng trường; không `strcpy`, không `gets`. Giả định bộ nhớ không cạn. |
| **Integer overflow** | Parse chữ số từng ký tự, kiểm tra trước nhân 10 và cộng; dùng `int64_t` cho giá; mọi giá <= 9e15; kiểm tra mức tăng bằng phép trừ trong miền giá hợp lệ |
| **Memory access safety** | tra `.find()` trước khi sử dụng map, không tin ID do client cung cấp, duyệt danh sách `pollfd` và dọn kết nối sau khi xử lý I/O |
| **Authorization** | Chỉ chủ phòng được thêm hoặc rút vật phẩm. Chỉ thành viên phòng được xem vật phẩm, tố giá hoặc mua ngay. Người bán không được mua hoặc tố giá vật phẩm của mình. |
| **Session** | mỗi account 1 socket online, 1 room tại một thời điểm, logout/disconnect giải phóng room membership |
| **Lập lịch I/O và giả định tài nguyên** | Mỗi vòng `poll()` gọi `accept()` tối đa một lần, `recv()` và `send()` tối đa một lần trên mỗi socket sẵn sàng tương ứng. Đây là cách lập lịch I/O, không phải hạn mức số lượng hoặc dung lượng hàng đợi. Giả định tài nguyên không cạn; hệ điều hành vẫn có giới hạn file descriptor. Các thao tác PostgreSQL và xử lý khác vẫn chạy đồng bộ. |
| **Confidentiality of stored passwords** | OpenSSL PBKDF2-HMAC-SHA256 120k iterations, random 16-byte salt; OpenSSL constant-time comparison; chỉ hash/salt được lưu vào PostgreSQL |
| **Activity log** | file `activity.log` 0600, ghi nối tiếp theo thời gian; không ghi mật khẩu |

Server khôi phục trạng thái đấu giá từ PostgreSQL sau khi khởi động lại. Người dùng phải kết nối, đăng nhập và vào phòng lại. Đồ án chưa hỗ trợ TLS, giới hạn số lần thử mật khẩu, chống phát lại thông điệp hay thanh toán.

## 5. Checklist chấm điểm (20 điểm)

| Mục | Điểm tối đa | Vị trí triển khai |
|---|---:|---|
| Xử lý truyền dòng | 1 | `server.cpp` -> `receive_from()`, `client.cpp` -> stdin/socket buffering |
| Cơ chế vào/ra socket server | 2 | `server.cpp` -> `run()`, `poll()`, `send_to()` |
| Đăng ký/quản lý tài khoản | 2 | `REGISTER`; `persistence_pg.cpp` + PBKDF2 trong `persistence.cpp` |
| Đăng nhập/quản lý phiên | 2 | `LOGIN`, `LOGOUT`, `session_user()`, `end_session()` |
| Kiểm soát quyền phòng | 1 | `joined_room()` và kiểm tra `room.owner` trong `item_command()` |
| Tạo phòng đấu giá | 1 | `CREATE_ROOM` |
| Liệt kê phòng | 1 | `LIST_ROOMS` |
| Tạo vật phẩm đấu giá | 3 | `ADD_ITEM`, `start_next()` |
| Xóa/rút vật phẩm | 1 | `WITHDRAW_ITEM` (chỉ QUEUED) |
| Tham gia phòng | 2 | `JOIN_ROOM`, `LEAVE_ROOM`, check 1 room/user |
| Tố giá | 2 | `BID`, `check_timers()`, `finish_item()` |
| Mua trực tiếp | 1 | `BUY_NOW` |
| Log hoạt động | 1 | `logger.cpp` |

Đây là **bảng đối chiếu chức năng với rubric**, không phải lời cam kết chấm điểm thực tế của giảng viên.

## 6. Kịch bản trình diễn trước giảng viên

1. Mở server ở Terminal 1; mở 3 client ở Terminal 2/3/4.
2. Đăng ký + đăng nhập Alice, Bob, Carol; thử đăng nhập Bob lần thứ hai từ client khác và chứng minh bị từ chối.
3. Alice tạo room 1; Bob và Carol tham gia; Bob thử JOIN phòng khác (bị từ chối).
4. Bob thử `ADD_ITEM` và bị từ chối vì không phải chủ phòng.
5. Alice thêm 3 món. Giả sử các món có ID 1, 2, 3. Món 1 có giá khởi điểm 100.000 đồng và giá mua ngay 200.000 đồng.
6. Món 1 tự động lên đấu. Alice thử `WITHDRAW_ITEM 1` và bị từ chối, sau đó rút được món đang chờ bằng `WITHDRAW_ITEM 2`.
7. Bob thử `BID 1 105000` rồi `BID 1 110000`. Cả phòng chỉ nhận thông báo cho lần tố giá hợp lệ.
8. Carol gửi `BID 1 120000`. Sau 3 thông báo, Carol mua được món 1 và món 3 tự động lên đấu.
9. Bob gửi `BUY_NOW 1` và nhận lỗi 409. Kiểm tra `LIST_ITEMS` thấy `ACTIVE=3`, sau đó gửi `BUY_NOW 3` để mua món 3.
10. Kiểm tra PostgreSQL (`users`, `rooms`, `items`, `bids`) và `activity.log`; restart server và xem các phòng/vật phẩm vẫn còn.

## 7. Client và giao thức

Client C++ dùng menu đánh số, tự mã hóa từng trường và nhận thông báo qua `poll()` ngay cả khi người dùng đang nhập. Client dùng blocking socket, đặt `SO_SNDTIMEO` 3 giây và gọi `send_all()` để gửi đủ lệnh hoặc báo lỗi. Server dùng nonblocking socket, `poll()` với timeout 100 ms và `send_to()` để gửi một phần dữ liệu mỗi lượt, lưu `output_offset` trong `Client` để gửi tiếp khi có `POLLOUT`. Nhấn Enter trên trường rỗng để hủy nhập. Ví dụ, nhập tên phòng `Equipment auction` sẽ tạo lệnh `CREATE_ROOM "Equipment auction"`.

`include/protocol.h` định nghĩa 14 lệnh, 18 mã phản hồi và cách xử lý dấu nháy. Server kiểm tra cú pháp và số trường trong `command()` trước khi xử lý tài khoản, phòng (`room_command()`) và vật phẩm (`item_command()`). Client kiểm tra mã và tên thông báo theo [đặc tả giao thức](PROTOCOL.md).

## 8. Lưu trữ PostgreSQL

- [schema.sql](database/schema.sql) tạo 4 bảng. Chỉ mục duy nhất có điều kiện giới hạn mỗi phòng ở một vật phẩm `ACTIVE`.
- Một tiến trình server quản lý trạng thái trong RAM. `src/persistence_pg.cpp` dùng `PQexecParams` để truyền tham số. Server chỉ cập nhật RAM khi thao tác ghi tương ứng thành công.
- Mỗi lần tố giá, server cập nhật vật phẩm và ghi lịch sử giá trong cùng một giao dịch. Khi bán, server ghi kết quả và kích hoạt món kế tiếp theo FIFO trong một giao dịch khác. Sau khi PostgreSQL xác nhận, server mới thông báo cho phòng.
- `load_state()` nạp lại tài khoản, phòng và vật phẩm. ID kế tiếp bằng ID lớn nhất cộng một. Server dùng mốc thời gian lưu trong `next_notice_ms` để khôi phục lịch thông báo, sau đó đo thời gian bằng `steady_clock`.
- `logger.cpp` chỉ ghi nối tiếp vào `activity.log`; mỗi dòng gồm thời gian, hành động, username và chi tiết, phân cách bằng tab. Nếu ghi file thất bại, server báo lỗi qua `stderr`. Lịch sử tố giá và kết quả đấu giá vẫn được lưu trong `bids` và `items`.

## 9. Kiểm thử

`tests/integration_test.py` kiểm tra giao thức và nghiệp vụ qua TCP thật. `tests/run_postgres_tests.py` tạo schema tạm, chạy bộ test TCP, đối chiếu dữ liệu trong PostgreSQL, thử danh sách lớn và ID phòng/vật phẩm lớn rồi dọn schema. Tùy chọn `--many-connections` kiểm thử 1100 kết nối TCP đồng thời. Xem [hướng dẫn chạy kiểm thử](README.md#7-kiểm-thử).
