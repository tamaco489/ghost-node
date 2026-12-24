#include "ghost/db/environment.hpp"

#include <charconv>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <system_error>

namespace ghost::db {
namespace {

constexpr const char* kPortName = "GHOST_DB_PORT";

std::uint16_t parse_port(const std::string& text) {
  std::uint16_t port = 0;
  const char* end = text.data() + text.size();
  const auto [parsed_end, error] = std::from_chars(text.data(), end, port);
  if (error != std::errc() || parsed_end != end || port == 0) {
    throw std::invalid_argument(std::string(kPortName) +
                                " は 1 から 65535 の整数にする");
  }
  return port;
}

}  // namespace

ConnectionOptions connection_options_from(const Environment& environment) {
  std::string missing;
  const auto read = [&](const char* name) -> std::string {
    const char* value = environment(name);
    if (value == nullptr || *value == '\0') {
      missing += missing.empty() ? "" : ", ";
      missing += name;
      return "";
    }
    return value;
  };

  ConnectionOptions options;
  options.host = read("GHOST_DB_HOST");
  const std::string port = read(kPortName);
  options.user = read("GHOST_DB_USER");
  options.password = read("GHOST_DB_PASSWORD");
  options.database = read("GHOST_DB_NAME");
  if (!missing.empty()) {
    throw std::invalid_argument("環境変数が足りない: " + missing);
  }
  options.port = parse_port(port);
  return options;
}

}  // namespace ghost::db
