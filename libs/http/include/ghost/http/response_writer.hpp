#pragma once

#include <chrono>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "ghost/http/header.hpp"

namespace ghost::http {

// ExpectContinue を受けるときに、そのまま送るバイト列
inline constexpr std::string_view kContinueResponse =
  "HTTP/1.1 100 Continue\r\n\r\n";

// 指示付き初期化で一部のメンバーだけを書けるように、すべてに初期値を付ける。
struct Response {
  // 200 から 599 まで
  int status = 200;
  // 空なら Content-Type を付けない
  std::string content_type = {};
  // 次のヘッダーは入れられない。
  // Date、Content-Length、Content-Type、Connection、Transfer-Encoding
  std::vector<Header> headers = {};
  std::string body = {};
  // false なら Connection: close を付ける
  bool keep_alive = true;
  // true なら、body の長さを Content-Length に書き、body は送らない。
  // HEAD への応答に使う
  bool omit_body = false;
};

// 応答をバイト列に組み立てる。Date を使い回すため、スレッドの間で共有しない。
class ResponseWriter {
 public:
  // now には、固定した時刻ではなく実時間を渡す。
  // 204 と 304 では、body と content_type を無視する。
  // 次のときは、std::invalid_argument を投げる。
  // - ステータスが範囲の外
  // - ヘッダーに使えない名前や、改行などの制御文字を含む値がある
  [[nodiscard]] std::string serialize(
    const Response& response,
    std::chrono::system_clock::time_point now
  );

 private:
  std::optional<std::chrono::sys_seconds> date_second_;
  std::string date_;
};

}  // namespace ghost::http
