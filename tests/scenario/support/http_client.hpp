#pragma once

#include <curl/curl.h>

#include <chrono>
#include <map>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace ghost::scenario {

// ASCII の大文字と小文字を区別しない順序。
struct LessIgnoreCase {
  using is_transparent = void;
  bool operator()(std::string_view left, std::string_view right) const;
};

// 名前の大文字と小文字を区別しない。同じ名前を 2 つ以上持てる。
using Headers = std::multimap<std::string, std::string, LessIgnoreCase>;

struct HttpRequest {
  std::string method = "GET";
  // `/` で始まる。クエリも含む。正規化も符号化もせず、書いたとおりに送る
  std::string path = "/";
  // Content-Type は、書いたときだけ送る。
  // Host を書くと、libcurl が付けるものと入れ替わる。重複は送れない。
  // 値が空白だけのヘッダーは送れない
  Headers headers = {};
  // 空なら、本文を送らない。POST と PUT では Content-Length: 0 になる
  std::string body = {};
  // 接続から応答を読み終えるまでの上限。過ぎると、接続を閉じる
  std::chrono::milliseconds timeout{10'000};
};

struct HttpResponse {
  int status = 0;
  Headers headers;
  std::string body;
  // このリクエストのために新しく開いた接続の数。使い回せたら 0
  long new_connections = 0;

  // 最初の値。なければ nullopt。
  [[nodiscard]] std::optional<std::string> header(std::string_view name) const;
  // 本文が JSON でなければ、例外を投げてテストを失敗にする。
  [[nodiscard]] nlohmann::json json() const;
};

// 応答を受け取れなかった。接続の失敗、切断、時間切れなど。
class TransportError : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

// 1 つのポートに HTTP のリクエストを送る。接続は、続けて送る間は使い回す。
// 1 つのオブジェクトを複数のスレッドで同時に使わない。スレッドごとに作れば安全。
class HttpClient {
 public:
  HttpClient(std::string_view host, std::string_view port);

  // 4xx と 5xx も、応答として返す。リダイレクトは追わない。
  // request.timeout 以内に応答を受け取り終えなければ、TransportError を投げる。
  //
  // 使い回した接続が応答の前に切れると、libcurl は新しい接続で送り直す。
  // POST でも送り直すので、切断は見えない。
  // - 切断を確かめるときは、新しい HttpClient の 1 件目で送る
  // - 接続が続いたことは、new_connections が 0 かで確かめる
  HttpResponse send(const HttpRequest& request);
  HttpResponse get(std::string path);

 private:
  struct Cleanup {
    void operator()(CURL* handle) const { curl_easy_cleanup(handle); }
  };

  std::string origin_;
  std::unique_ptr<CURL, Cleanup> handle_;
};

// JSON の本文を PUT で送る。
HttpResponse put(HttpClient& client, const std::string& path,
                 const std::string& body);

// 環境変数の接続先につなぐクライアントを作る。scripts/test-scenario.sh が渡す。
[[nodiscard]] HttpClient load_client();
[[nodiscard]] HttpClient admin_client();

}  // namespace ghost::scenario
