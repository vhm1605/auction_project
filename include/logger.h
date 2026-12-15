#pragma once
#include <string>
namespace logger {
void log_activity(const std::string& directory, const std::string& action,
                  const std::string& username, const std::string& detail = "");
}
