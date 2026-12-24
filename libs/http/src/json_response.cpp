#include "ghost/http/json_response.hpp"

#include <nlohmann/json.hpp>

namespace ghost::http {

Response json_response(int status, const nlohmann::json& body) {
  // 既定の error_handler_t::strict は、UTF-8 として壊れた文字列で例外を投げる
  // DOC: https://json.nlohmann.me/api/basic_json/dump/
  return {.status = status,
          .content_type = "application/json",
          .body = body.dump(-1, ' ', false,
                            nlohmann::json::error_handler_t::replace)};
}

}  // namespace ghost::http
