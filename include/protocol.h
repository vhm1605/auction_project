#pragma once
#include <cstddef>
#include <initializer_list>
#include <string>
#include <vector>
#include <utility>

namespace protocol {
// Application-layer status codes; request identifiers are uppercase keywords.
// All wire lines terminate with CRLF. Space separates fields; quote text as needed.
inline constexpr char CRLF[] = "\r\n";
using Fields = std::initializer_list<std::string>;
enum class Code : int {
  CONNECTED = 100,
  ITEM_STARTED = 110,
  MEMBER_EVENT = 111,
  ITEM_EVENT = 113,
  NEW_BID = 120,
  CLOSING_NOTICE = 121,
  ITEM_SOLD = 130,
  QUEUE_EMPTY = 131,
  OK = 200,
  ROOM_DATA = 201,
  ITEM_DATA = 202,
  INVALID_REQUEST = 400,
  AUTH_ERROR = 401,
  FORBIDDEN = 403,
  NOT_FOUND = 404,
  INVALID_STATE = 409,
  INVALID_DATA = 422,
  LIMIT_REACHED = 429,
  STORAGE_FAILED = 501,
};

/** @brief Validate request keyword and number of fields (including keyword). */
inline bool valid_request(const std::string& name, std::size_t count) {
  struct RequestSpec { const char* name; std::size_t fields; };
  static constexpr RequestSpec requests[] = {
    {"REGISTER", 3}, {"LOGIN", 3}, {"LOGOUT", 1},
    {"CREATE_ROOM", 2}, {"LIST_ROOMS", 1}, {"JOIN_ROOM", 2}, {"LEAVE_ROOM", 1},
    {"ADD_ITEM", 5}, {"LIST_ITEMS", 1}, {"WITHDRAW_ITEM", 2},
    {"BID", 3}, {"BUY_NOW", 2}, {"HELP", 1}, {"EXIT", 1}
  };
  for (const auto& request : requests)
    if (name == request.name) return count == request.fields;
  return false;
}

/** @brief Return the stable symbolic name associated with a status code. */
inline const char* message_name(Code code) {
  switch (code) {
    case Code::CONNECTED: return "CONNECTED";
    case Code::ITEM_STARTED: return "ITEM_STARTED";
    case Code::MEMBER_EVENT: return "MEMBER_EVENT";
    case Code::ITEM_EVENT: return "ITEM_EVENT";
    case Code::NEW_BID: return "NEW_BID";
    case Code::CLOSING_NOTICE: return "CLOSING_NOTICE";
    case Code::ITEM_SOLD: return "ITEM_SOLD";
    case Code::QUEUE_EMPTY: return "QUEUE_EMPTY";
    case Code::OK: return "OK";
    case Code::ROOM_DATA: return "ROOM_DATA";
    case Code::ITEM_DATA: return "ITEM_DATA";
    case Code::INVALID_REQUEST: return "INVALID_REQUEST";
    case Code::AUTH_ERROR: return "AUTH_ERROR";
    case Code::FORBIDDEN: return "FORBIDDEN";
    case Code::NOT_FOUND: return "NOT_FOUND";
    case Code::INVALID_STATE: return "INVALID_STATE";
    case Code::INVALID_DATA: return "INVALID_DATA";
    case Code::LIMIT_REACHED: return "LIMIT_REACHED";
    case Code::STORAGE_FAILED: return "STORAGE_FAILED";
  }
  return "UNKNOWN_STATUS";
}

/** @brief Encode a single wire field. Spaces, quotes and backslashes are escaped. */
inline std::string encode_field(const std::string& field) {
  if (!field.empty() && field.find_first_of(" \"\\") == std::string::npos) return field;
  std::string out = "\"";
  for (char ch : field) {
    if (ch == '"' || ch == '\\') out += '\\';
    out += ch;
  }
  return out + '"';
}

/** @brief Parse space-separated tokens with optional quoted fields. */
inline bool parse(const std::string& line, std::vector<std::string>& fields) {
  fields.clear();
  if (line.find('|') != std::string::npos) return false; // Reject legacy syntax, even inside quotes.
  std::size_t i = 0;
  while (i < line.size()) {
    if (line[i] == ' ') return false;
    std::string field;
    if (line[i] == '"') {
      ++i;
      bool closed = false;
      while (i < line.size()) {
        char ch = line[i++];
        if (ch == '"') { closed = true; break; }
        if (ch == '\\') {
          if (i == line.size() || (line[i] != '\\' && line[i] != '"')) return false;
          ch = line[i++];
        }
        field += ch;
      }
      if (!closed) return false;
    } else {
      while (i < line.size() && line[i] != ' ') {
        if (line[i] == '"' || line[i] == '\\') return false;
        field += line[i++];
      }
    }
    fields.push_back(std::move(field));
    if (i == line.size()) break;
    if (line[i++] != ' ' || i == line.size()) return false;
  }
  return !fields.empty();
}

/** @brief Encode each field separately and join fields with a single space. */
inline std::string format(Code code, Fields fields = {}) {
  std::string line = std::to_string(static_cast<int>(code)) + " " + message_name(code);
  for (const auto& field : fields) {
    line += ' ';
    line += encode_field(field);
  }
  return line;
}
} // namespace protocol
