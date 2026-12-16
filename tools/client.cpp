#include "network_utils.h"
#include "protocol.h"
#include <arpa/inet.h>
#include <vector>
#include <csignal>
#include <cerrno>
#include <string_view>
#include <iostream>
#include <netinet/in.h>
#include <netdb.h>
#include <poll.h>
#include <sys/time.h>
#include <sys/socket.h>
#include <unistd.h>

struct MenuCommand {
  const char* name;
  const char* label;
  std::vector<const char*> fields;
};
static const std::vector<MenuCommand> commands = {
  {"EXIT", "Exit", {}},
  {"REGISTER", "Register", {"Username", "Password"}},
  {"LOGIN", "Login", {"Username", "Password"}},
  {"LOGOUT", "Logout", {}},
  {"CREATE_ROOM", "Create room", {"Room name"}},
  {"LIST_ROOMS", "List rooms", {}},
  {"JOIN_ROOM", "Join room", {"Room ID"}},
  {"LEAVE_ROOM", "Leave room", {}},
  {"ADD_ITEM", "Add item", {"Item name", "Description", "Starting price", "Buy now price"}},
  {"LIST_ITEMS", "List items", {}},
  {"WITHDRAW_ITEM", "Withdraw item", {"Item ID"}},
  {"BID", "Place bid", {"Active item ID", "Bid amount"}},
  {"BUY_NOW", "Buy now", {"Active item ID"}},
  {"HELP", "Help", {}}
};

/**
 * @brief Print the numbered client menu.
 */
static void print_menu() {
  std::cout << "\n===== AUCTION MENU =====\n";
  for (size_t i = 1; i < commands.size(); ++i)
    std::cout << i << ". " << commands[i].label << '\n';
  std::cout << "0. Exit\nChoice: " << std::flush;
}

/**
 * @brief Collect command fields without blocking socket notifications.
 */
class MenuInput {
  size_t choice = 0, field = 0;
  bool collecting = false;
  std::string command;
public:
  void prompt() const {
    std::cout << (collecting ? commands[choice].fields[field] : "Choice") << ": " << std::flush;
  }
  bool accept(const std::string& line, std::string& output) {
    if (!collecting) {
      int64_t number = 0;
      const auto last_choice = static_cast<int64_t>(commands.size() - 1);
      if (line != "0" && !network::parse_positive(line, number, last_choice)) {
        std::cout << "Invalid choice.\n"; prompt(); return false;
      }
      choice = static_cast<size_t>(number);
      field = 0;
      command = commands[choice].name;
      collecting = !commands[choice].fields.empty();
      if (collecting) { prompt(); return false; }
    } else {
      if (line.empty()) {
        collecting = false; command.clear(); print_menu(); return false;
      }
      if (line.find_first_of("\r\n") != std::string::npos) {
        std::cout << "Invalid input. CR/LF is not allowed inside a field.\n"; prompt(); return false;
      }
      command += ' '; command += protocol::encode_field(line);
      if (++field < commands[choice].fields.size()) { prompt(); return false; }
      collecting = false;
    }
    output = command; command.clear(); return true;
  }
};

static bool parse_response(const std::string& line, std::vector<std::string>& fields) {
  int64_t numeric = 0;
  if (!network::printable_ascii(line) || !protocol::parse(line, fields) ||
      fields.size() < 2 || fields[0].size() != 3 ||
      !network::parse_positive(fields[0], numeric, 599) || numeric < 100) return false;
  const std::string_view name = protocol::message_name(static_cast<protocol::Code>(numeric));
  return name != "UNKNOWN_STATUS" && fields[1] == name;
}

// Text-based TCP client. Can receive server notifications while keyboard is idle.
int main(int argc, char* argv[]) {
  std::signal(SIGPIPE, SIG_IGN);
  const char* host = argc > 1 ? argv[1] : "127.0.0.1";
  int64_t port_num = 8080;
  if (argc > 2 && !network::parse_positive(argv[2], port_num, 65535)) {
    std::cerr << "Invalid port\n"; return 1;
  }
  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_protocol = IPPROTO_TCP;
  hints.ai_flags = AI_NUMERICSERV;
  addrinfo* addresses = nullptr;
  const std::string service = std::to_string(port_num);
  const int result = getaddrinfo(host, service.c_str(), &hints, &addresses);
  if (result != 0) {
    std::cerr << "getaddrinfo: " << gai_strerror(result) << '\n';
    return 1;
  }
  int fd = -1;
  int last_error = EHOSTUNREACH;
  for (const addrinfo* ai = addresses; ai != nullptr; ai = ai->ai_next) {
    int candidate = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
    if (candidate < 0) { last_error = errno; continue; }
    if (connect(candidate, ai->ai_addr, ai->ai_addrlen) == 0) {
      fd = candidate;
      break;
    }
    last_error = errno;
    close(candidate);
  }
  freeaddrinfo(addresses);
  if (fd < 0) { errno = last_error; perror("connect"); return 1; }
  // Avoid indefinite write block for a slow or nonresponsive server.
  timeval send_timeout{3, 0};
  if (setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &send_timeout, sizeof(send_timeout)) < 0) {
    perror("setsockopt SO_SNDTIMEO"); close(fd); return 1;
  }
  std::cout << "Connected to " << host << " (port " << port_num << ")\n";
  std::cout << "Press Enter on an empty field to cancel current input.\n";
  MenuInput menu;
  print_menu();
  std::string keyboard, incoming;
  bool input_open = true;
  while (true) {
    pollfd sockets[] = {{fd, POLLIN, 0}, {input_open ? STDIN_FILENO : -1, POLLIN, 0}};
    int nready = poll(sockets, 2, -1);
    if (nready < 0) { if (errno == EINTR) continue; perror("poll"); break; }
    if (sockets[0].revents & (POLLERR | POLLNVAL)) {
      std::cerr << "Socket error\n"; close(fd); return 1;
    }
    if (sockets[0].revents & (POLLIN | POLLHUP)) {
      char bytes[4096];
      ssize_t n = recv(fd, bytes, sizeof(bytes), 0);
      if (n < 0 && errno == EINTR) continue;
      if (n <= 0) { std::cout << "Server closed connection\n"; break; }
      for (ssize_t i = 0; i < n; ++i) {
        if (bytes[i] == '\n') {
          if (incoming.empty() || incoming.back() != '\r') {
            std::cerr << "Invalid server line ending\n"; close(fd); return 1;
          }
          incoming.pop_back();
          std::vector<std::string> fields;
          if (!parse_response(incoming, fields)) {
            std::cerr << "Invalid server message code or fields\n"; close(fd); return 1;
          }
          std::cout << "\n[SERVER] " << fields[0] << ' ' << fields[1];
          for (std::size_t j = 2; j < fields.size(); ++j)
            std::cout << ' ' << protocol::encode_field(fields[j]);
          std::cout << '\n' << std::flush;
          if (fields[0] == "200" && fields.size() == 3 && fields[2] == "EXIT") { close(fd); return 0; }
          incoming.clear();
          if (input_open) menu.prompt();
        } else if (!incoming.empty() && incoming.back() == '\r') {
          std::cerr << "Invalid server line ending\n"; close(fd); return 1;
        } else {
          incoming.push_back(bytes[i]);
        }
      }
    }
    if (input_open && (sockets[1].revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL))) {
      char bytes[1024];
      ssize_t n = read(STDIN_FILENO, bytes, sizeof(bytes));
      if (n < 0 && errno == EINTR) continue;
      if (n <= 0) {
        input_open = false;
        const std::string exit_command = std::string("EXIT") + protocol::CRLF;
        if (!network::send_all(fd, exit_command.data(), exit_command.size())) {
          std::cerr << "Send failed\n"; close(fd); return 1;
        }
      } else {
        for (ssize_t i = 0; i < n; ++i) {
          if (bytes[i] == '\n') {
            if (!keyboard.empty() && keyboard.back() == '\r') keyboard.pop_back();
            std::string command;
            if (menu.accept(keyboard, command)) {
              command += protocol::CRLF;
              if (!network::send_all(fd, command.data(), command.size())) {
                std::cerr << "Send failed\n"; close(fd); return 1;
              }
              if (command == "EXIT\r\n") { input_open = false; break; }
              print_menu();
            }
            keyboard.clear();
          } else keyboard.push_back(bytes[i]);
        }
      }
    }
  }
  close(fd);
  return 0;
}
