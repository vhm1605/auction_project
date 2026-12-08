# Auction application protocol (compact)

TCP, printable ASCII text fields, CRLF (`\r\n`). Request: `COMMAND [fields...]`. Response/event: `CODE MESSAGE [fields...]`. One fixed message name per code. Error descriptions are quoted human-readable English text, not additional identifiers. Fields containing spaces, quotes or backslashes use the existing quoting and escaping rules. Pipes are not allowed in wire fields. Rebuild server and client together.

## Requests and successful responses

| Request | Success response |
|---|---|
| `REGISTER username password` | `200 OK REGISTER username` |
| `LOGIN username password` | `200 OK LOGIN username` |
| `LOGOUT` | `200 OK LOGOUT` |
| `CREATE_ROOM room_name` | `200 OK CREATE_ROOM room_id room_name` |
| `LIST_ROOMS` | `200 OK LIST_ROOMS room_count` |
| `JOIN_ROOM room_id` | `200 OK JOIN_ROOM room_id room_name` |
| `LEAVE_ROOM` | `200 OK LEAVE_ROOM` |
| `ADD_ITEM name description start_price buy_now_price` | `200 OK ADD_ITEM item_id` |
| `WITHDRAW_ITEM item_id` | `200 OK WITHDRAW_ITEM item_id` |
| `LIST_ITEMS` | `200 OK LIST_ITEMS item_count ACTIVE=active_item_id` |
| `BID amount` | `200 OK BID item_id amount` |
| `BUY_NOW` | `200 OK BUY_NOW item_id amount` |
| `HELP` | `200 OK HELP command1 command2 ...` |
| `EXIT` | `200 OK EXIT` |

LIST_ROOMS and LIST_ITEMS send one data message per row after the count response. HELP lists all 14 requests. EXIT sends OK before closing.

## Event and data formats

- `100 CONNECTED message`
- `110 ITEM_STARTED room_id item_id name description start_price buy_now_price`
- `111 MEMBER_EVENT room_id JOIN/LEAVE username`
- `113 ITEM_EVENT room_id ADD/WITHDRAW item_id [name]`
- `120 NEW_BID room_id item_id bidder amount`
- `121 CLOSING_NOTICE room_id item_id notice_count highest_bidder highest_price`
- `130 ITEM_SOLD room_id item_id buyer final_price mode`
- `131 QUEUE_EMPTY room_id`
- `200 OK COMMAND [fields...]`
- `201 ROOM_DATA LIST_ROOMS room_id room_name owner member_count`
- `202 ITEM_DATA LIST_ITEMS item_id status name description start_price buy_now_price highest_price highest_bidder buyer`

JOIN/LEAVE and ADD/WITHDRAW are alternative literal actions; name is present only for ADD. Sale mode is BID or BUY_NOW. Broadcasts are scoped to room members.

## Errors

Format: `CODE MESSAGE "DESCRIPTION"`.

| Code | Message | Description |
|---|---|---|
| 400 | INVALID_REQUEST | Invalid or oversized message |
| 400 | INVALID_REQUEST | Invalid line ending |
| 400 | INVALID_REQUEST | Invalid command or argument count |
| 401 | AUTH_ERROR | Session already authenticated |
| 401 | AUTH_ERROR | Log in first |
| 401 | AUTH_ERROR | Log out first |
| 401 | AUTH_ERROR | Invalid username or password |
| 401 | AUTH_ERROR | Account already logged in elsewhere |
| 401 | AUTH_ERROR | Account already exists |
| 403 | FORBIDDEN | Only the room owner can withdraw items |
| 403 | FORBIDDEN | Only the room owner can add items |
| 403 | FORBIDDEN | The seller cannot buy their own item |
| 403 | FORBIDDEN | The seller cannot bid on their own item |
| 404 | NOT_FOUND | Room not found |
| 404 | NOT_FOUND | Item not found |
| 409 | INVALID_STATE | Not in a room |
| 409 | INVALID_STATE | No active item |
| 409 | INVALID_STATE | Item is not queued |
| 409 | INVALID_STATE | Already in a room |
| 422 | INVALID_DATA | Invalid price |
| 422 | INVALID_DATA | Invalid bid amount |
| 422 | INVALID_DATA | Invalid room ID |
| 422 | INVALID_DATA | Invalid item ID |
| 422 | INVALID_DATA | Invalid account format |
| 422 | INVALID_DATA | Invalid item name or description |
| 422 | INVALID_DATA | Invalid room name |
| 429 | LIMIT_REACHED | Room ID limit reached |
| 429 | LIMIT_REACHED | Item ID limit reached |
| 501 | STORAGE_FAILED | Storage operation failed |

19 distinct response/event codes; 14 requests. The first queued item starts automatically when the room is idle. Other auction rules and the database schema are unchanged.
