#include "support/http_client.hpp"

#include <sys/socket.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdlib>
#include <format>
#include <new>
#include <utility>

namespace ghost::scenario {
namespace {

// ロケールに左右されない
char to_lower(char c) {
  return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
}

template <typename Value>
void set_option(CURL* handle, CURLoption option, Value value) {
  if (const CURLcode code = curl_easy_setopt(handle, option, value);
      code != CURLE_OK) {
    throw std::runtime_error(std::string("curl_easy_setopt: ") +
                             curl_easy_strerror(code));
  }
}

// 閉じるときに RST を送り、こちら側に TIME_WAIT を残さない。
// 多くはテストの側から閉じる。
// TIME_WAIT が残ると、送信元のポートが足りなくなる。
// DOC: https://curl.se/libcurl/c/CURLOPT_SOCKOPTFUNCTION.html
// DOC: https://man7.org/linux/man-pages/man7/socket.7.html
int abort_on_close(void* /*data*/, curl_socket_t socket,
                   curlsocktype /*purpose*/) noexcept {
  const linger option{.l_onoff = 1, .l_linger = 0};
  if (setsockopt(socket, SOL_SOCKET, SO_LINGER, &option, sizeof(option)) != 0) {
    return CURL_SOCKOPT_ERROR;
  }
  return CURL_SOCKOPT_OK;
}

class HeaderList {
 public:
  HeaderList() = default;
  ~HeaderList() { curl_slist_free_all(list_); }

  HeaderList(const HeaderList&) = delete;
  HeaderList& operator=(const HeaderList&) = delete;
  HeaderList(HeaderList&&) = delete;
  HeaderList& operator=(HeaderList&&) = delete;

  void append(const std::string& line) {
    curl_slist* list = curl_slist_append(list_, line.c_str());
    if (list == nullptr) {
      throw std::bad_alloc();
    }
    list_ = list;
  }

  [[nodiscard]] curl_slist* get() const { return list_; }

 private:
  curl_slist* list_ = nullptr;
};

// 例外を libcurl の C の関数に通さないように、noexcept にする
std::size_t append_body(char* data, std::size_t size, std::size_t count,
                        void* body) noexcept {
  static_cast<std::string*>(body)->append(data, size * count);
  return size * count;
}

void set_body(CURL* handle, const HttpRequest& request) {
  if (request.method == "HEAD") {
    // 指定しないと、届かない本文を待ち続ける
    set_option(handle, CURLOPT_NOBODY, 1L);
    return;
  }
  if (!request.body.empty() || request.method == "POST" ||
      request.method == "PUT") {
    set_option(handle, CURLOPT_POSTFIELDSIZE_LARGE,
               static_cast<curl_off_t>(request.body.size()));
    set_option(handle, CURLOPT_POSTFIELDS, request.body.c_str());
  }
}

std::string environment(const char* name) {
  // NOLINTNEXTLINE(concurrency-mt-unsafe): 環境変数を書き換える処理がない
  const char* value = std::getenv(name);
  if (value == nullptr) {
    throw std::runtime_error(std::string(name) +
                             " がない。just test-scenario で動かす");
  }
  return value;
}

}  // namespace

bool LessIgnoreCase::operator()(std::string_view left,
                                std::string_view right) const {
  return std::ranges::lexicographical_compare(left, right, {}, to_lower,
                                              to_lower);
}

std::optional<std::string> HttpResponse::header(std::string_view name) const {
  // 同じ名前が複数あるとき、find はどれを返すか決まっていない
  const auto found = headers.lower_bound(name);
  if (found == headers.end() || headers.key_comp()(name, found->first)) {
    return std::nullopt;
  }
  return found->second;
}

nlohmann::json HttpResponse::json() const {
  return nlohmann::json::parse(body);
}

HttpClient::HttpClient(std::string_view host, std::string_view port)
    : origin_("http://" + std::string(host) + ":" + std::string(port)),
      handle_(curl_easy_init()) {
  if (handle_ == nullptr) {
    throw std::runtime_error("curl_easy_init に失敗した");
  }
}

HttpResponse HttpClient::send(const HttpRequest& request) {
  CURL* handle = handle_.get();
  HttpResponse response;
  std::array<char, CURL_ERROR_SIZE> error{};

  // 前のリクエストの設定を消す。接続は残る
  curl_easy_reset(handle);
  set_option(handle, CURLOPT_ERRORBUFFER, error.data());
  set_option(handle, CURLOPT_NOSIGNAL, 1L);
  set_option(handle, CURLOPT_SOCKOPTFUNCTION, &abort_on_close);
  set_option(handle, CURLOPT_TIMEOUT_MS,
             static_cast<long>(request.timeout.count()));
  // 空の文字列は、環境変数のプロキシも使わない指定になる
  // DOC: https://curl.se/libcurl/c/CURLOPT_PROXY.html
  set_option(handle, CURLOPT_PROXY, "");
  // URL に書いたパスは、`#` より後ろが消え、ASCII の外が符号化される
  // DOC: https://curl.se/libcurl/c/CURLOPT_REQUEST_TARGET.html
  set_option(handle, CURLOPT_URL, origin_.c_str());
  set_option(handle, CURLOPT_REQUEST_TARGET, request.path.c_str());
  set_option(handle, CURLOPT_WRITEFUNCTION, &append_body);
  set_option(handle, CURLOPT_WRITEDATA, static_cast<void*>(&response.body));
  set_body(handle, request);
  set_option(handle, CURLOPT_CUSTOMREQUEST, request.method.c_str());

  HeaderList headers;
  if (!request.headers.contains("Content-Type")) {
    // libcurl が、フォームの Content-Type を付けるのを止める
    headers.append("Content-Type:");
  }
  for (const auto& [name, value] : request.headers) {
    // 値が空のヘッダーは、`:` ではなく `;` で終えないと送られない
    // DOC: https://curl.se/libcurl/c/CURLOPT_HTTPHEADER.html
    headers.append(value.empty() ? name + ";"
                                 : std::format("{}: {}", name, value));
  }
  set_option(handle, CURLOPT_HTTPHEADER, headers.get());

  const CURLcode code = curl_easy_perform(handle);
  // error は、この関数を抜けると消える
  set_option(handle, CURLOPT_ERRORBUFFER, static_cast<char*>(nullptr));
  if (code != CURLE_OK) {
    // 接続の失敗は、文章だけでは原因を分けられないので、OS のエラーの番号も出す
    // DOC: https://curl.se/libcurl/c/CURLINFO_OS_ERRNO.html
    long os_errno = 0;
    curl_easy_getinfo(handle, CURLINFO_OS_ERRNO, &os_errno);
    throw TransportError(std::format(
        "{} {}{}: {} ({}, errno {})", request.method, origin_, request.path,
        curl_easy_strerror(code), error.data(), os_errno));
  }

  long status = 0;
  curl_easy_getinfo(handle, CURLINFO_RESPONSE_CODE, &status);
  response.status = static_cast<int>(status);
  // DOC: https://curl.se/libcurl/c/CURLINFO_NUM_CONNECTS.html
  curl_easy_getinfo(handle, CURLINFO_NUM_CONNECTS, &response.new_connections);
  // DOC: https://curl.se/libcurl/c/curl_easy_nextheader.html
  curl_header* header = nullptr;
  while ((header = curl_easy_nextheader(handle, CURLH_HEADER, -1, header)) !=
         nullptr) {
    response.headers.emplace(header->name, header->value);
  }
  return response;
}

HttpResponse HttpClient::get(std::string path) {
  return send({.path = std::move(path)});
}

HttpResponse put(HttpClient& client, const std::string& path,
                 const std::string& body) {
  return client.send({.method = "PUT",
                      .path = path,
                      .headers = {{"Content-Type", "application/json"}},
                      .body = body});
}

HttpClient load_client() {
  return {environment("GHOST_SCENARIO_HOST"),
          environment("GHOST_SCENARIO_LOAD_PORT")};
}

HttpClient admin_client() {
  return {environment("GHOST_SCENARIO_HOST"),
          environment("GHOST_SCENARIO_ADMIN_PORT")};
}

}  // namespace ghost::scenario
