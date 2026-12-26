#include "support/request.hpp"

#include <string>
#include <utility>

#include "support/http_client.hpp"

namespace ghost::scenario {

HttpRequest authorized_request(std::int64_t user_id, std::string method,
                               std::string path, std::string body) {
  return {
      .method = std::move(method),
      .path = std::move(path),
      .headers = {{"Authorization", "Bearer user-" + std::to_string(user_id)}},
      .body = std::move(body)};
}

HttpRequest authorized_json_request(std::int64_t user_id, std::string method,
                                    std::string path, std::string body) {
  HttpRequest request = authorized_request(user_id, std::move(method),
                                           std::move(path), std::move(body));
  request.headers.emplace("Content-Type", "application/json");
  return request;
}

HttpRequest without_token(HttpRequest request) {
  request.headers.erase("Authorization");
  return request;
}

}  // namespace ghost::scenario
