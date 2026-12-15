#include "network_utils.h"
#include <cerrno>
#include <fcntl.h>
#include <sys/socket.h>

namespace network {
bool set_nonblocking(int fd) {
  int flags = fcntl(fd, F_GETFL, 0);
  return flags >= 0 && fcntl(fd, F_SETFL, flags | O_NONBLOCK) >= 0;
}

// Used by the small terminal client. The server uses nonblocking output queues.
bool send_all(int fd, const void* data, size_t length) {
  const char* p = static_cast<const char*>(data);
  size_t sent = 0;
  while (sent < length) {
    ssize_t n = send(fd, p + sent, length - sent, MSG_NOSIGNAL);
    if (n > 0) { sent += static_cast<size_t>(n); continue; }
    if (n < 0 && errno == EINTR) continue;
    return false;
  }
  return true;
}

// Accept only printable ASCII bytes.
bool printable_ascii(const std::string& s) {
  for (unsigned char c : s)
    if (c < 0x20 || c > 0x7e) return false;
  return true;
}

bool valid_text(const std::string& s, size_t limit, bool allow_spaces) {
  return !s.empty() && s.size() <= limit && printable_ascii(s) &&
         (allow_spaces || s.find(' ') == std::string::npos);
}

bool valid_username(const std::string& s) {
  return valid_text(s, MAX_TEXT_LENGTH, false);
}

bool valid_password(const std::string& s) {
  return valid_text(s, MAX_TEXT_LENGTH, false);
}

bool parse_positive(const std::string& s, int64_t& out, int64_t max_value) {
  if (s.empty() || max_value < 1) return false;
  int64_t result = 0;
  for (char c : s) {
    if (c < '0' || c > '9') return false;
    int digit = c - '0';
    if (digit > max_value || result > (max_value - digit) / 10) return false;
    result = result * 10 + digit;
  }
  if (result < 1) return false;
  out = result;
  return true;
}
}
