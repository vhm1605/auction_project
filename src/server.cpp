#define _POSIX_C_SOURCE 200809L
#include "server_state.h"
#include "network_utils.h"
#include "protocol.h"
#include "persistence.h"
#include "persistence_pg.h"
#include "logger.h"
#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <netinet/in.h>
#include <sys/stat.h>
#include <arpa/inet.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#include <utility>

using Clock = std::chrono::steady_clock;
namespace {
using protocol::Code;
using std::to_string;
constexpr size_t MAX_QUEUE = 64 * 1024;

std::string status_name(data::Status s) {
  switch (s) {
    case data::Status::QUEUED: return "QUEUED";
    case data::Status::ACTIVE: return "ACTIVE";
    case data::Status::SOLD: return "SOLD";
    case data::Status::WITHDRAWN: return "WITHDRAWN";
  }
  return "UNKNOWN";
}

class AuctionServer {
  data::State state_;
  persistence::PostgresPersistence db_;
  std::string directory_;
  const int bid_timeout_, notice_gap_;

  void set_line(data::Client& client, data::Reply& reply, Code code, protocol::Fields fields) {
    reply.line = protocol::format(code, fields);
    if (reply.line.size() > network::MAX_LINE || reply.line.size() + 2 > MAX_QUEUE - client.queued_bytes) {
      client.drop = true; // slow client or invalid outgoing line
      return;
    }
    reply.line += protocol::CRLF;
    client.queued_bytes += reply.line.size();
  }

  data::Reply* queue(int fd, Code code, protocol::Fields fields = {}) {
    auto it = state_.clients.find(fd);
    if (it == state_.clients.end() || it->second.drop) return nullptr;
    data::Client& client = it->second;
    auto& reply = client.output.emplace_back();
    set_line(client, reply, code, fields);
    return client.drop ? nullptr : &reply;
  }

  void error(int fd, Code code, const std::string& message) {
    queue(fd, code, {message});
  }

  void storage_error(int fd) {
    error(fd, Code::STORAGE_FAILED, "Storage operation failed");
  }

  void broadcast(const data::Room& room, Code code, protocol::Fields fields = {}) {
    for (const std::string& name : room.members) {
      auto u = state_.users.find(name);
      if (u != state_.users.end() && u->second.socket_fd >= 0)
        queue(u->second.socket_fd, code, fields);
    }
  }

  data::Room* joined_room(const data::User& user) {
    if (!user.room_id) return nullptr;
    auto r = state_.rooms.find(user.room_id);
    if (r == state_.rooms.end() || !r->second.members.count(user.username)) return nullptr;
    return &r->second;
  }

  void leave_room(data::User& user) {
    auto* room = joined_room(user);
    user.room_id = 0;
    if (!room) return;
    room->members.erase(user.username);
    const auto id = to_string(room->id);
    broadcast(*room, Code::MEMBER_EVENT, {id, "LEAVE", user.username});
    logger::log_activity(directory_, "LEAVE_ROOM", user.username, id);
  }

  data::User* session_user(int fd, const data::Client& client) {
    if (client.username.empty()) return nullptr;
    auto it = state_.users.find(client.username);
    if (it == state_.users.end() || it->second.socket_fd != fd) return nullptr;
    return &it->second;
  }

  void end_session(data::User& user, data::Client& client, const std::string& reason) {
    leave_room(user);
    user.socket_fd = -1;
    client.username.clear();
    logger::log_activity(directory_, reason, user.username);
  }

  static data::Item* find_item(data::Room& room, int64_t id) {
    for (auto& item : room.items)
      if (item.id == id) return &item;
    return nullptr;
  }

  static data::Item* first_queued(data::Room& room) {
    for (auto& item : room.items)
      if (item.status == data::Status::QUEUED) return &item;
    return nullptr;
  }

  // Call only after PostgreSQL has committed the activation.
  void activate_in_memory(data::Room& room, data::Item& item) {
    item.status = data::Status::ACTIVE;
    item.highest_price = item.start_price;
    room.active_id = item.id;
    broadcast(room, Code::ITEM_STARTED,
              {to_string(room.id), to_string(item.id), item.name, item.description,
               to_string(item.start_price), to_string(item.buy_now_price)});
    logger::log_activity(directory_, "START_ITEM", item.seller, to_string(item.id));
  }

  bool start_next(data::Room& room) {
    if (room.active_id != 0) return true;
    data::Item* next = first_queued(room);
    if (!next) return true;
    if (!db_.activate_item(room.id, next->id)) return false;
    activate_in_memory(room, *next);
    return true;
  }

  void announce_notice(const data::Room& room, const data::Item& item) {
    const auto count = to_string(item.notifications);
    broadcast(room, Code::CLOSING_NOTICE,
              {to_string(room.id), to_string(item.id), count + "/3",
               item.highest_bidder, to_string(item.highest_price)});
    logger::log_activity(directory_, "NOTICE", item.highest_bidder,
                         to_string(item.id) + " #" + count);
  }

  bool finish_item(data::Room& room, data::Item& item, const std::string& buyer,
                   const std::string& mode) {
    auto* next = first_queued(room);
    const bool timed = mode == "BID";
    const auto amount = timed ? item.highest_price : item.buy_now_price;
    const int saved_notices = timed ? 3 : item.notifications;
    if (!db_.finish_item(item.id, buyer, amount, room.id, next ? next->id : 0, saved_notices)) {
      std::cerr << "Database settlement failed: " << db_.last_error() << '\n';
      return false;
    }
    item.status = data::Status::SOLD;
    item.buyer = buyer;
    item.final_price = amount;
    item.notifications = saved_notices;
    const auto sold_id = to_string(item.id);
    room.active_id = 0;
    if (timed) announce_notice(room, item);
    broadcast(room, Code::ITEM_SOLD,
              {to_string(room.id), sold_id, buyer, to_string(amount), mode});
    logger::log_activity(directory_, "SOLD_" + mode, buyer, sold_id + " price=" + to_string(amount));
    if (next) activate_in_memory(room, *next);
    else broadcast(room, Code::QUEUE_EMPTY, {to_string(room.id)});
    return true;
  }

  static int64_t deadline_ms(int seconds) {
    using SysClock = std::chrono::system_clock;
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               SysClock::now().time_since_epoch()).count() + static_cast<int64_t>(seconds) * 1000;
  }

  void check_timers() {
    Clock::time_point now = Clock::now();
    for (auto& kv : state_.rooms) {
      data::Room& room = kv.second;
      if (!start_next(room) || !room.active_id) continue;
      auto* item = find_item(room, room.active_id);
      if (!item || item->status != data::Status::ACTIVE || item->highest_bidder.empty() ||
          now < item->next_notification) continue;
      const int count = item->notifications + 1;
      if (count == 3) {
        // Commit the sale before announcing the last notice and the winner.
        finish_item(room, *item, item->highest_bidder, "BID");
      } else if (db_.save_notice(item->id, count, deadline_ms(notice_gap_))) {
        item->notifications = count;
        item->next_notification = now + std::chrono::seconds(notice_gap_);
        announce_notice(room, *item);
      } else {
        std::cerr << "Database notice failed: " << db_.last_error() << '\n';
      }
    }
  }

  void command(int fd, data::Client& client) {
    std::vector<std::string> v;
    if (!protocol::parse(client.input_line, v) || !protocol::valid_request(v[0], v.size()))
      return error(fd, Code::INVALID_REQUEST, "Invalid command or argument count");
    const auto& action = v[0];
    const auto& username = client.username;

    if (action == "HELP") {
      queue(fd, Code::OK,
            {"HELP", "REGISTER", "LOGIN", "LOGOUT", "CREATE_ROOM", "LIST_ROOMS", "JOIN_ROOM",
             "LEAVE_ROOM", "ADD_ITEM", "LIST_ITEMS", "WITHDRAW_ITEM", "BID", "BUY_NOW", "HELP", "EXIT"});
      return;
    }
    if (action == "EXIT") {
      client.closing = true;
      queue(fd, Code::OK, {action});
      return;
    }
    if (action == "REGISTER") {
      if (!username.empty()) return error(fd, Code::AUTH_ERROR, "Log out first");
      if (!network::valid_username(v[1]) || !network::valid_password(v[2]))
        return error(fd, Code::INVALID_DATA, "Invalid account format");
      if (state_.users.count(v[1])) return error(fd, Code::AUTH_ERROR, "Account already exists");
      data::User u;
      u.username = v[1];
      if (!persistence::make_password_hash(v[2], u.salt_hex, u.password_hash_hex) ||
          !db_.add_user(u)) return storage_error(fd);
      state_.users.emplace(v[1], std::move(u));
      queue(fd, Code::OK, {"REGISTER", v[1]});
      logger::log_activity(directory_, "REGISTER", v[1]);
      return;
    }
    if (action == "LOGIN") {
      if (!username.empty()) return error(fd, Code::AUTH_ERROR, "Session already authenticated");
      auto user = state_.users.find(v[1]);
      // Short circuit on invalid credentials; do not reveal which field failed.
      if (user == state_.users.end() || !network::valid_password(v[2]) ||
          !persistence::password_matches(v[2], user->second.salt_hex, user->second.password_hash_hex))
        return error(fd, Code::AUTH_ERROR, "Invalid username or password");
      if (user->second.socket_fd >= 0) return error(fd, Code::AUTH_ERROR, "Account already logged in elsewhere");
      user->second.socket_fd = fd;
      user->second.room_id = 0;
      client.username = v[1];
      queue(fd, Code::OK, {"LOGIN", v[1]});
      logger::log_activity(directory_, "LOGIN", v[1]);
      return;
    }
    auto* user = session_user(fd, client);
    if (!user) return error(fd, Code::AUTH_ERROR, "Log in first");
    if (action == "LOGOUT") {
      end_session(*user, client, action);
      queue(fd, Code::OK, {action});
      return;
    }
    room_command(fd, *user, v);
  }

  void room_command(int fd, data::User& user, const std::vector<std::string>& v) {
    const auto& action = v[0];
    const auto& username = user.username;
    auto* current = joined_room(user);
    if (current && (action == "JOIN_ROOM" || action == "CREATE_ROOM"))
      return error(fd, Code::INVALID_STATE, "Already in a room");
    if (action == "CREATE_ROOM") {
      if (!network::valid_text(v[1], 64)) return error(fd, Code::INVALID_DATA, "Invalid room name");
      if (state_.next_room_id > data::MAX_ROOM_ID) return error(fd, Code::LIMIT_REACHED, "Room ID limit reached");
      const int id = static_cast<int>(state_.next_room_id);
      data::Room room{id, v[1], username, {username}, {}}; // Creator joins immediately.
      if (!db_.create_room(room)) return storage_error(fd);
      ++state_.next_room_id;
      state_.rooms.emplace(id, std::move(room));
      user.room_id = id;
      queue(fd, Code::OK, {"CREATE_ROOM", to_string(id), v[1]});
      logger::log_activity(directory_, "CREATE_ROOM", username, to_string(id));
      return;
    }
    if (action == "LIST_ROOMS") {
      // Freeze the count now. send_to streams only these rooms, one row at a time.
      auto* reply = queue(fd, Code::OK, {"LIST_ROOMS", to_string(state_.rooms.size())});
      if (reply) {
        reply->next_room = state_.rooms.cbegin();
        reply->rooms_left = state_.rooms.size();
      }
      return;
    }
    if (action == "JOIN_ROOM") {
      int64_t rid;
      if (!network::parse_positive(v[1], rid, data::MAX_ROOM_ID))
        return error(fd, Code::INVALID_DATA, "Invalid room ID");
      auto r = state_.rooms.find(static_cast<int>(rid));
      if (r == state_.rooms.end()) return error(fd, Code::NOT_FOUND, "Room not found");
      r->second.members.insert(username);
      user.room_id = r->first;
      queue(fd, Code::OK, {"JOIN_ROOM", v[1], r->second.name});
      broadcast(r->second, Code::MEMBER_EVENT, {v[1], "JOIN", username});
      logger::log_activity(directory_, "JOIN_ROOM", username, v[1]);
      return;
    }
    if (!current) return error(fd, Code::INVALID_STATE, "Not in a room");
    if (action == "LEAVE_ROOM") {
      leave_room(user);
      queue(fd, Code::OK, {action});
      return;
    }
    item_command(fd, username, *current, v);
  }

  void item_command(int fd, const std::string& username, data::Room& room,
                    const std::vector<std::string>& v) {
    const auto& action = v[0];
    if (action == "ADD_ITEM") {
      if (room.owner != username) return error(fd, Code::FORBIDDEN, "Only the room owner can add items");
      if (!network::valid_text(v[1], 80) || !network::valid_text(v[2], 240))
        return error(fd, Code::INVALID_DATA, "Invalid item name or description");
      int64_t start = 0, buy = 0;
      if (!network::parse_positive(v[3], start) || !network::parse_positive(v[4], buy) ||
          start > network::MAX_PRICE - network::MIN_INCREMENT ||
          buy < start + network::MIN_INCREMENT) return error(fd, Code::INVALID_DATA, "Invalid price");
      if (state_.next_item_id > data::MAX_ITEM_ID) return error(fd, Code::LIMIT_REACHED, "Item ID limit reached");
      const int id = state_.next_item_id;
      data::Item item;
      item.id = id;
      item.name = v[1]; item.description = v[2]; item.seller = username;
      item.start_price = start; item.buy_now_price = buy; item.highest_price = start;
      if (!db_.create_item(room.id, item)) return storage_error(fd);
      ++state_.next_item_id;
      room.items.push_back(std::move(item));
      queue(fd, Code::OK, {"ADD_ITEM", to_string(id)});
      broadcast(room, Code::ITEM_EVENT, {to_string(room.id), "ADD", to_string(id), v[1]});
      logger::log_activity(directory_, "ADD_ITEM", username, to_string(id));
      // An idle room starts its oldest queued item automatically.
      if (!start_next(room)) {
        std::cerr << "Automatic activation failed: " << db_.last_error() << '\n';
      }
      return;
    }
    if (action == "LIST_ITEMS") {
      queue(fd, protocol::Code::OK,
            {"LIST_ITEMS", std::to_string(room.items.size()), "ACTIVE=" + std::to_string(room.active_id)});
      for (const auto& item : room.items)
        queue(fd, protocol::Code::ITEM_DATA,
              {"LIST_ITEMS", std::to_string(item.id), status_name(item.status), item.name, item.description,
               std::to_string(item.start_price), std::to_string(item.buy_now_price), std::to_string(item.highest_price),
               item.highest_bidder.empty() ? "NONE" : item.highest_bidder, item.buyer.empty() ? "NONE" : item.buyer});
      return;
    }
    if (action != "WITHDRAW_ITEM" && action != "BID" && action != "BUY_NOW")
      return error(fd, Code::INVALID_REQUEST, "Invalid command or argument count");
    if (action == "WITHDRAW_ITEM" && room.owner != username)
      return error(fd, Code::FORBIDDEN, "Only the room owner can withdraw items");
    int64_t id;
    if (!network::parse_positive(v[1], id, data::MAX_ITEM_ID))
      return error(fd, Code::INVALID_DATA, "Invalid item ID");
    if (action == "WITHDRAW_ITEM") {
      auto* item = find_item(room, id);
      if (!item) return error(fd, Code::NOT_FOUND, "Item not found");
      if (item->status != data::Status::QUEUED) return error(fd, Code::INVALID_STATE, "Item is not queued");
      if (!db_.withdraw_item(room.id, item->id)) return storage_error(fd);
      item->status = data::Status::WITHDRAWN;
      queue(fd, Code::OK, {action, v[1]});
      broadcast(room, Code::ITEM_EVENT, {to_string(room.id), "WITHDRAW", v[1]});
      logger::log_activity(directory_, action, username, v[1]);
      return;
    }

    // Neither BID nor BUY_NOW may apply to a different item after a sale.
    auto* item = room.active_id ? find_item(room, room.active_id) : nullptr;
    if (!item || item->status != data::Status::ACTIVE) return error(fd, Code::INVALID_STATE, "No active item");
    if (item->id != id) return error(fd, Code::INVALID_STATE, "Active item changed");
    if (item->seller == username)
      return error(fd, Code::FORBIDDEN, action == "BID" ? "The seller cannot bid on their own item"
                                                       : "The seller cannot buy their own item");
    if (action == "BID") {
      int64_t amount;
      if (!network::parse_positive(v[2], amount) ||
          amount - item->highest_price < network::MIN_INCREMENT ||
          amount >= item->buy_now_price) return error(fd, Code::INVALID_DATA, "Invalid bid amount");
      if (!db_.save_bid(item->id, username, amount, deadline_ms(bid_timeout_))) return storage_error(fd);
      item->highest_price = amount;
      item->highest_bidder = username;
      item->notifications = 0;
      item->next_notification = Clock::now() + std::chrono::seconds(bid_timeout_);
      queue(fd, Code::OK, {"BID", to_string(item->id), to_string(amount)});
      broadcast(room, Code::NEW_BID,
                {to_string(room.id), to_string(item->id), username, to_string(amount)});
      logger::log_activity(directory_, "BID", username, to_string(item->id) + " amount=" + to_string(amount));
      return;
    }
    if (!finish_item(room, *item, username, "BUY_NOW")) return storage_error(fd);
    queue(fd, Code::OK, {action, to_string(item->id), to_string(item->buy_now_price)});
  }

  void receive_from(int fd, data::Client& c) {
    char bytes[4096];
    auto& line = c.input_line;
    // Bound per-client work so one noisy client cannot starve timers.
    for (int batch = 0; batch < 4 && !c.drop && !c.closing; ++batch) {
      ssize_t n = recv(fd, bytes, sizeof(bytes), 0);
      if (n < 0 && errno == EINTR) continue;
      if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return;
      if (n <= 0) { c.drop = true; return; }
      for (ssize_t i = 0; i < n && !c.drop && !c.closing; ++i) {
        const auto ch = static_cast<unsigned char>(bytes[i]);
        const bool after_cr = !line.empty() && line.back() == '\r';
        if (ch == '\n') {
          if (after_cr) {
            line.pop_back();
            command(fd, c);
          } else {
            error(fd, Code::INVALID_REQUEST, "Invalid line ending");
          }
          line.clear();
        } else if (after_cr || ch == 0x7f || (ch != '\r' && (ch < 0x20 || line.size() >= network::MAX_LINE))) {
          error(fd, Code::INVALID_REQUEST, "Invalid or oversized message");
          c.closing = true;
        } else {
          line.push_back(bytes[i]);
        }
      }
    }
  }

  void send_to(int fd, data::Client& c) {
    size_t sent = 0;
    while (!c.output.empty() && sent < MAX_QUEUE && !c.drop) {
      auto& reply = c.output.front();
      const auto& msg = reply.line;
      const auto n = send(fd, msg.data() + c.output_offset, msg.size() - c.output_offset, MSG_NOSIGNAL);
      if (n < 0 && errno == EINTR) continue;
      if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return;
      if (n <= 0) { c.drop = true; return; }
      const auto written = static_cast<size_t>(n);
      sent += written;
      c.output_offset += written;
      c.queued_bytes -= written;
      if (c.output_offset < msg.size()) continue;

      c.output_offset = 0;
      if (!reply.rooms_left) {
        c.output.pop_front();
      } else {
        const auto& [id, room] = *reply.next_room++;
        --reply.rooms_left;
        set_line(c, reply, Code::ROOM_DATA,
                 {"LIST_ROOMS", to_string(id), room.name, room.owner, to_string(room.members.size())});
      }
    }
  }

public:
  AuctionServer(std::string directory, int bid_timeout, int notice_gap)
      : directory_(std::move(directory)), bid_timeout_(bid_timeout), notice_gap_(notice_gap) {}

  int run(int port, const std::string& connection) {
    struct stat dir_stat{};
    if (directory_.empty() || directory_.size() > 1024 ||
        (mkdir(directory_.c_str(), 0700) < 0 && errno != EEXIST) ||
        lstat(directory_.c_str(), &dir_stat) != 0 || !S_ISDIR(dir_stat.st_mode) ||
        dir_stat.st_uid != geteuid() || (dir_stat.st_mode & 0077) != 0) {
      std::cerr << "Cannot create private log directory\n";
      return 1;
    }
    if (!db_.connect_db(connection) || !db_.load_state(state_)) {
      std::cerr << "Cannot initialize PostgreSQL: " << db_.last_error() << '\n';
      return 1;
    }
    logger::set_database(&db_);
    int listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd < 0) { perror("socket"); return 1; }
    int opt = 1;
    setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<uint16_t>(port));
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(listen_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0 ||
        listen(listen_fd, 32) < 0 || !network::set_nonblocking(listen_fd)) {
      perror("bind/listen/nonblocking"); close(listen_fd); return 1;
    }
    if (listen_fd >= FD_SETSIZE) {
      std::cerr << "Listening descriptor exceeds select() FD_SETSIZE limit\n";
      close(listen_fd); return 1;
    }
    std::cout << "Auction server (PostgreSQL) listening on port " << port << "; loaded " << state_.users.size()
              << " accounts, " << state_.rooms.size() << " rooms; bid timeout " << bid_timeout_ << "s; notice gap " << notice_gap_ << "s\n" << std::flush;

    for (;;) {
      check_timers();
      fd_set readfds, writefds;
      FD_ZERO(&readfds); FD_ZERO(&writefds);
      FD_SET(listen_fd, &readfds);
      int max_fd = listen_fd;
      for (const auto& [fd, c] : state_.clients) {
        if (c.drop || (c.closing && c.output.empty())) continue;
        if (!c.closing) FD_SET(fd, &readfds);
        if (!c.output.empty()) FD_SET(fd, &writefds);
        max_fd = std::max(max_fd, fd);
      }
      timeval timeout{0, 100000}; // check timers every 100ms
      int ready = select(max_fd + 1, &readfds, &writefds, nullptr, &timeout);
      if (ready < 0 && errno != EINTR) { perror("select"); break; }
      if (ready > 0 && FD_ISSET(listen_fd, &readfds)) {
        for (int accept_batch = 0; accept_batch < 32; ++accept_batch) {
          int fd = accept(listen_fd, nullptr, nullptr);
          if (fd < 0) {
            if (errno == EINTR) continue;
            if (errno != EAGAIN && errno != EWOULDBLOCK) perror("accept");
            break;
          }
          if (fd >= FD_SETSIZE || !network::set_nonblocking(fd)) {
            close(fd); continue;
          }
          state_.clients.try_emplace(fd);
          queue(fd, Code::CONNECTED, {"Send HELP for commands"});
        }
      }
      // Handlers only flag closed connections. Erase them after all ready I/O.
      if (ready > 0) {
        for (auto& [fd, c] : state_.clients) {
          if (!c.closing && !c.drop && FD_ISSET(fd, &readfds)) receive_from(fd, c);
          if (!c.drop && FD_ISSET(fd, &writefds)) send_to(fd, c);
        }
      }
      for (auto it = state_.clients.begin(); it != state_.clients.end();) {
        auto& [fd, c] = *it;
        if (c.drop || (c.closing && c.output.empty())) {
          if (auto* user = session_user(fd, c)) end_session(*user, c, "DISCONNECT");
          close(fd);
          it = state_.clients.erase(it);
        } else {
          ++it;
        }
      }
    }
    close(listen_fd);
    return 1;
  }
};

}

int main(int argc, char* argv[]) {
  signal(SIGPIPE, SIG_IGN);
  int port = 8080, bid_timeout = 180, notice_gap = 30;
  std::string directory = "./auction_data";
  const char* env_conn = std::getenv("DB_CONN_STR");
  std::string connection = env_conn ? env_conn : "";
  for (int i = 1; i < argc; i += 2) {
    if (i + 1 >= argc) { std::cerr << "Missing option value\n"; return 2; }
    const std::string flag = argv[i];
    const char* value = argv[i + 1];
    if (flag == "--data-dir") directory = value;
    else if (flag == "--db-conn") connection = value;
    else {
      int* option = nullptr;
      if (flag == "--port") option = &port;
      else if (flag == "--bid-timeout") option = &bid_timeout;
      else if (flag == "--notice-gap") option = &notice_gap;
      else { std::cerr << "Unknown flag: " << flag << '\n'; return 2; }
      int64_t number;
      if (!network::parse_positive(value, number, flag == "--port" ? 65535 : 3600)) return 2;
      *option = static_cast<int>(number);
    }
  }
  if (connection.empty()) {
    std::cerr << "Set DB_CONN_STR for PostgreSQL (or pass --db-conn).\n";
    return 2;
  }
  AuctionServer server(directory, bid_timeout, notice_gap);
  return server.run(port, connection);
}
