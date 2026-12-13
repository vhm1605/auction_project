# Giao thức ứng dụng đấu giá qua TCP

Giao thức gồm 14 lệnh và 19 mã phản hồi hoặc sự kiện. Mỗi thông điệp kết thúc bằng CRLF (`\r\n`).

- Client gửi yêu cầu theo dạng `COMMAND [fields...]`.
- Server gửi phản hồi và sự kiện theo dạng `CODE MESSAGE [fields...]`. Mỗi mã số `CODE` tương ứng với một tên thông báo `MESSAGE` cố định.

## Quy tắc phân tách các trường

- Dùng đúng một dấu cách ASCII giữa hai trường. Không đặt dấu cách ở đầu hoặc cuối dòng và không dùng nhiều dấu cách liên tiếp để phân tách các trường.
- Nếu một trường chứa dấu cách, dấu nháy kép hoặc dấu gạch chéo ngược, hãy đặt toàn bộ trường trong cặp dấu nháy kép. Bên trong cặp dấu nháy, viết `\"` để biểu diễn một dấu nháy kép và `\\` để biểu diễn một dấu gạch chéo ngược.
- Ký tự `|` bị cấm ở mọi vị trí trong thông điệp, kể cả bên trong cặp dấu nháy.

Khi người dùng nhập dữ liệu qua menu, client tự thêm dấu nháy cho từng trường khi cần. Ở phía server, hàm `protocol::format` mã hóa từng trường rồi ghép chúng bằng dấu cách.

Khi phòng chưa có vật phẩm đang đấu giá, server tự động đưa vật phẩm đầu tiên trong hàng đợi lên đấu giá. Trong ví dụ dưới đây, client gửi lệnh ở dòng đầu. Server xác nhận đã thêm vật phẩm, sau đó thông báo cho cả phòng về vật phẩm mới và phiên đấu giá vừa bắt đầu.

```text
ADD_ITEM "Laptop Pro" "Used 14\" screen" 100000 200000
200 OK ADD_ITEM 4
113 ITEM_EVENT 1 ADD 4 "Laptop Pro"
110 ITEM_STARTED 1 4 "Laptop Pro" "Used 14\" screen" 100000 200000
```

## Yêu cầu và phản hồi thành công

| Chức năng | Yêu cầu | Phản hồi thành công |
|---|---|---|
| Đăng ký tài khoản | `REGISTER username password` | `200 OK REGISTER username` |
| Đăng nhập | `LOGIN username password` | `200 OK LOGIN username` |
| Đăng xuất | `LOGOUT` | `200 OK LOGOUT` |
| Tạo phòng và tự động vào phòng | `CREATE_ROOM room_name` | `200 OK CREATE_ROOM room_id room_name` |
| Liệt kê các phòng | `LIST_ROOMS` | `200 OK LIST_ROOMS room_count` |
| Vào phòng | `JOIN_ROOM room_id` | `200 OK JOIN_ROOM room_id room_name` |
| Rời phòng | `LEAVE_ROOM` | `200 OK LEAVE_ROOM` |
| Thêm vật phẩm | `ADD_ITEM name description start_price buy_now_price` | `200 OK ADD_ITEM item_id` |
| Rút vật phẩm đang chờ | `WITHDRAW_ITEM item_id` | `200 OK WITHDRAW_ITEM item_id` |
| Liệt kê vật phẩm trong phòng | `LIST_ITEMS` | `200 OK LIST_ITEMS item_count ACTIVE=active_item_id` |
| Tố giá | `BID item_id amount` | `200 OK BID item_id amount` |
| Mua ngay | `BUY_NOW item_id` | `200 OK BUY_NOW item_id amount` |
| Xem danh sách lệnh | `HELP` | `200 OK HELP command1 command2 ...` |
| Đóng kết nối | `EXIT` | `200 OK EXIT` |

Với `LIST_ROOMS` và `LIST_ITEMS`, server trả về số lượng trước, sau đó gửi một thông điệp dữ liệu cho mỗi phòng hoặc vật phẩm. `HELP` liệt kê đủ 14 lệnh. Với `EXIT`, server gửi `200 OK EXIT` trước khi đóng kết nối.

### Chọn vật phẩm để tố giá hoặc mua ngay

Lấy ID vật phẩm từ sự kiện `110 ITEM_STARTED` hoặc trường `ACTIVE=` trong phản hồi `LIST_ITEMS`. Ví dụ, để tố giá hoặc mua ngay vật phẩm số 4, gửi `BID 4 110000` hoặc `BUY_NOW 4`. Cả hai lệnh đều yêu cầu ID vật phẩm. Nếu thiếu tham số, server trả về `400 INVALID_REQUEST`.

Nếu người khác đã mua vật phẩm số 4 và phòng đã chuyển sang vật phẩm số 5, server từ chối lệnh đến muộn cho vật phẩm số 4 với phản hồi `409 INVALID_STATE "Active item changed"`. Vật phẩm số 5 giữ nguyên trạng thái và giá.

Khi phòng chưa có vật phẩm đang đấu giá (`ACTIVE=0`), server trả về `409 INVALID_STATE "No active item"`. Hãy dùng `LIST_ITEMS` để kiểm tra trước khi chọn vật phẩm khác.

<a id="room-ids-and-database-upgrades"></a>

### ID phòng và nâng cấp cơ sở dữ liệu

ID phòng nhận mọi giá trị nguyên dương của kiểu `INTEGER` trong PostgreSQL, từ 1 đến 2.147.483.647. ID vật phẩm nằm trong khoảng từ 1 đến 999.999.

Với `LIST_ROOMS`, server gửi lần lượt từng phòng theo thứ tự ID tăng dần. Nếu một phòng được tạo sau khi server đã ghi nhận số lượng phòng, phòng đó sẽ xuất hiện trong lần liệt kê tiếp theo.

Với cơ sở dữ liệu mới, dùng trực tiếp `database/schema.sql`. Nếu cơ sở dữ liệu cũ còn giới hạn ID phòng ở sáu chữ số, hãy chạy lệnh sau một lần trước khi khởi động phiên bản server mới.

```sh
psql -X "$DB_CONN_STR" -v ON_ERROR_STOP=1 -f database/migrate_room_ids.sql
```

## Định dạng sự kiện và dữ liệu

| Ý nghĩa | Định dạng thông điệp |
|---|---|
| Đã kết nối | `100 CONNECTED message` |
| Bắt đầu đấu giá vật phẩm | `110 ITEM_STARTED room_id item_id name description start_price buy_now_price` |
| Thành viên vào hoặc rời phòng | `111 MEMBER_EVENT room_id JOIN/LEAVE username` |
| Thêm hoặc rút vật phẩm | `113 ITEM_EVENT room_id ADD/WITHDRAW item_id [name]` |
| Có người tố giá | `120 NEW_BID room_id item_id bidder amount` |
| Thông báo sắp kết thúc đấu giá | `121 CLOSING_NOTICE room_id item_id notice_count highest_bidder highest_price` |
| Đã bán vật phẩm | `130 ITEM_SOLD room_id item_id buyer final_price mode` |
| Hàng đợi trống | `131 QUEUE_EMPTY room_id` |
| Lệnh thành công | `200 OK COMMAND [fields...]` |
| Thông tin một phòng | `201 ROOM_DATA LIST_ROOMS room_id room_name owner member_count` |
| Thông tin một vật phẩm | `202 ITEM_DATA LIST_ITEMS item_id status name description start_price buy_now_price highest_price highest_bidder buyer` |

- Trong `MEMBER_EVENT`, server gửi `JOIN` khi thành viên vào phòng hoặc `LEAVE` khi thành viên rời phòng.
- Trong `ITEM_EVENT`, server gửi `ADD` khi thêm vật phẩm hoặc `WITHDRAW` khi rút vật phẩm. Trường `name` chỉ xuất hiện với `ADD`.
- Trong `ITEM_SOLD`, trường `mode` nhận giá trị `BID` nếu bán theo giá tố cao nhất hoặc `BUY_NOW` nếu người mua chọn mua ngay.
- Server chỉ gửi thông báo chung của phòng đến các thành viên trong phòng đó.

## Phản hồi lỗi

Server trả lỗi theo dạng `CODE MESSAGE "DESCRIPTION"`. Cột `DESCRIPTION` giữ nguyên nội dung server gửi qua TCP. Cột cuối giải thích từng lỗi bằng tiếng Việt.

| Mã | Tên thông báo | `DESCRIPTION` | Ý nghĩa |
|---|---|---|---|
| 400 | INVALID_REQUEST | Invalid or oversized message | Thông điệp không hợp lệ hoặc quá dài. |
| 400 | INVALID_REQUEST | Invalid line ending | Ký tự kết thúc dòng không hợp lệ. |
| 400 | INVALID_REQUEST | Invalid command or argument count | Lệnh không hợp lệ hoặc sai số lượng tham số. |
| 401 | AUTH_ERROR | Session already authenticated | Phiên hiện tại đã đăng nhập. |
| 401 | AUTH_ERROR | Log in first | Cần đăng nhập trước. |
| 401 | AUTH_ERROR | Log out first | Cần đăng xuất trước. |
| 401 | AUTH_ERROR | Invalid username or password | Tên đăng nhập hoặc mật khẩu không đúng. |
| 401 | AUTH_ERROR | Account already logged in elsewhere | Tài khoản đã đăng nhập ở một kết nối khác. |
| 401 | AUTH_ERROR | Account already exists | Tài khoản đã tồn tại. |
| 403 | FORBIDDEN | Only the room owner can withdraw items | Chỉ chủ phòng được rút vật phẩm. |
| 403 | FORBIDDEN | Only the room owner can add items | Chỉ chủ phòng được thêm vật phẩm. |
| 403 | FORBIDDEN | The seller cannot buy their own item | Người bán không được mua vật phẩm của mình. |
| 403 | FORBIDDEN | The seller cannot bid on their own item | Người bán không được tố giá vật phẩm của mình. |
| 404 | NOT_FOUND | Room not found | Không tìm thấy phòng. |
| 404 | NOT_FOUND | Item not found | Không tìm thấy vật phẩm. |
| 409 | INVALID_STATE | Not in a room | Bạn chưa vào phòng nào. |
| 409 | INVALID_STATE | No active item | Không có vật phẩm đang đấu giá. |
| 409 | INVALID_STATE | Active item changed | Phòng đã chuyển sang vật phẩm khác. |
| 409 | INVALID_STATE | Item is not queued | Vật phẩm không ở trạng thái chờ đấu giá. |
| 409 | INVALID_STATE | Already in a room | Bạn đang ở trong một phòng. |
| 422 | INVALID_DATA | Invalid price | Giá không hợp lệ. |
| 422 | INVALID_DATA | Invalid bid amount | Mức tố giá không hợp lệ. |
| 422 | INVALID_DATA | Invalid room ID | ID phòng không hợp lệ. |
| 422 | INVALID_DATA | Invalid item ID | ID vật phẩm không hợp lệ. |
| 422 | INVALID_DATA | Invalid account format | Tên đăng nhập hoặc mật khẩu không đúng định dạng. |
| 422 | INVALID_DATA | Invalid item name or description | Tên hoặc mô tả vật phẩm không hợp lệ. |
| 422 | INVALID_DATA | Invalid room name | Tên phòng không hợp lệ. |
| 429 | LIMIT_REACHED | Room ID limit reached | Đã hết ID phòng có thể cấp. |
| 429 | LIMIT_REACHED | Item ID limit reached | Đã hết ID vật phẩm có thể cấp. |
| 501 | STORAGE_FAILED | Storage operation failed | Thao tác lưu trữ dữ liệu thất bại. |
