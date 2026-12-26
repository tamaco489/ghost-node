#include "ghost/admin/random_handler.hpp"

#include <cstdint>
#include <optional>

#include "ghost/http/error.hpp"
#include "ghost/http/json_body.hpp"

namespace ghost::admin {
namespace {

// 2^53 - 1。JSON の数を double で読む道具でも、値が丸められない最大の整数
constexpr std::int64_t kMaxSeed = (std::int64_t{1} << 53U) - 1;

}  // namespace

server::Handler random_handler(sim::Random& random) {
  return [&random](const server::ExchangePtr& exchange) -> server::Step {
    http::JsonBody body(exchange->request.body);
    const std::int64_t seed = body.required_integer("seed", 0, kMaxSeed);
    if (const std::optional<http::Error> error =
          body.finish(http::UnknownFields::kReject)) {
      return http::error_response(*error);
    }
    random.reseed(static_cast<std::uint64_t>(seed));
    return http::Response{.status = 204};
  };
}

}  // namespace ghost::admin
