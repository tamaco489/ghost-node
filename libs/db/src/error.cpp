#include "ghost/db/error.hpp"

#include <algorithm>

namespace ghost::db {
namespace {

std::string with_sqlstate(const std::string& message,
                          std::string_view sqlstate) {
  if (sqlstate.empty()) {
    return message;
  }
  return message + " (SQLSTATE " + std::string(sqlstate) + ")";
}

}  // namespace

Error::Error(const std::string& message, std::string_view sqlstate,
             bool connection_lost)
    : std::runtime_error(with_sqlstate(message, sqlstate)),
      connection_lost_(connection_lost) {
  if (sqlstate.size() == sqlstate_.size()) {
    std::ranges::copy(sqlstate, sqlstate_.begin());
  }
}

std::string_view Error::sqlstate() const {
  if (sqlstate_.front() == '\0') {
    return {};
  }
  return {sqlstate_.data(), sqlstate_.size()};
}

}  // namespace ghost::db
