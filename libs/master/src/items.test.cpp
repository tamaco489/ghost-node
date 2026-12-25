#include "ghost/master/items.hpp"

#include <arpa/inet.h>
#include <gtest/gtest.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <array>
#include <chrono>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "ghost/db/error.hpp"
#include "ghost/metrics/metrics.hpp"
#include "ghost/server/server.hpp"
#include "ghost/sim/injection.hpp"
#include "ghost/sim/random.hpp"

namespace ghost::master {
namespace {

using std::chrono::milliseconds;
using Clock = std::chrono::steady_clock;

// 決めた行を返すか、決めた例外を投げる接続。
class FakeConnection final : public db::Connection {
 public:
  explicit FakeConnection(std::vector<db::Row> rows) : rows_(std::move(rows)) {}
  explicit FakeConnection(db::Error error) : error_(std::move(error)) {}

  [[nodiscard]] std::unique_ptr<db::Transaction> begin() override {
    return std::make_unique<FakeTransaction>(*this);
  }

 private:
  class FakeTransaction final : public db::Transaction {
   public:
    explicit FakeTransaction(const FakeConnection& connection)
        : connection_(connection) {}

    db::Result execute(const std::string& /*sql*/,
                       const std::vector<db::Value>& /*params*/) override {
      if (connection_.error_) {
        throw db::Error(*connection_.error_);
      }
      return {.rows = connection_.rows_};
    }
    void commit() override {}

   private:
    const FakeConnection& connection_;
  };

  std::vector<db::Row> rows_;
  std::optional<db::Error> error_;
};

Items make_items() {
  FakeConnection connection(std::vector<db::Row>{
      {std::int64_t{1001}, "鉄の剣", "weapon", 3, 1,
       std::optional<std::int32_t>()},
      {std::int64_t{4001}, "水薬", "consumable", 1, 99, 10},
      {std::int64_t{9'223'372'036'854'775'807}, "石", "material", 1, 99,
       std::optional<std::int32_t>()}});
  return Items(connection);
}

// 遅延を注入しないときの、処理の最初の 1 歩。
server::Step first_step(const Items& items, const std::string& item_id) {
  auto exchange = std::make_shared<server::Exchange>();
  exchange->parameters.emplace("item_id", item_id);
  return item_handler(items)(exchange);
}

void expect_error(const server::Step& step, int status, const std::string& code,
                  const std::string& message) {
  // Wait ではなく、すぐに応答を返す
  const auto* response = std::get_if<http::Response>(&step.action);
  ASSERT_NE(response, nullptr);
  EXPECT_EQ(response->status, status);
  EXPECT_TRUE(response->keep_alive);
  EXPECT_EQ(
      nlohmann::json::parse(response->body),
      nlohmann::json({{"error", {{"code", code}, {"message", message}}}}));
}

std::string load_failure(FakeConnection connection) {
  try {
    const Items items(connection);
  } catch (const std::exception& error) {
    return error.what();
  }
  return "";
}

TEST(Items, ReturnsPreparedBody) {
  const Items items = make_items();
  const auto expect_body = [&items](const std::string& id,
                                    const nlohmann::json& body) {
    SCOPED_TRACE(id);
    const server::Step step = first_step(items, id);
    const auto* wait = std::get_if<server::Wait>(&step.action);
    ASSERT_NE(wait, nullptr);
    EXPECT_EQ(wait->delay, milliseconds{0});
    const server::Step last = wait->next();
    const auto* response = std::get_if<http::Response>(&last.action);
    ASSERT_NE(response, nullptr);
    EXPECT_EQ(response->status, 200);
    EXPECT_EQ(response->content_type, "application/json");
    EXPECT_EQ(nlohmann::json::parse(response->body), body);
  };
  ASSERT_NO_FATAL_FAILURE(expect_body("1001", {{"id", 1001},
                                               {"name", "鉄の剣"},
                                               {"category", "weapon"},
                                               {"rarity", 3},
                                               {"max_stack", 1},
                                               {"stamina_recovery", nullptr}}));
  ASSERT_NO_FATAL_FAILURE(expect_body("4001", {{"id", 4001},
                                               {"name", "水薬"},
                                               {"category", "consumable"},
                                               {"rarity", 1},
                                               {"max_stack", 99},
                                               {"stamina_recovery", 10}}));
  ASSERT_NO_FATAL_FAILURE(
      expect_body("9223372036854775807", {{"id", 9'223'372'036'854'775'807},
                                          {"name", "石"},
                                          {"category", "material"},
                                          {"rarity", 1},
                                          {"max_stack", 99},
                                          {"stamina_recovery", nullptr}}));
}

TEST(Items, GroupsIdsByCategory) {
  const Items::IdsByCategory expected{{"weapon", {1001}},
                                      {"armor", {}},
                                      {"material", {9'223'372'036'854'775'807}},
                                      {"consumable", {4001}}};
  EXPECT_EQ(make_items().ids_by_category(), expected);
}

TEST(Items, RejectsInvalidId) {
  const Items items = make_items();
  for (const std::string id :
       {"", "0", "-1", "+1001", "01001", " 1001", "1001 ", "1001a", "1001.0",
        "abc", "0x3e9", "１００１", "9223372036854775808",
        "100000000000000000000000000000"}) {
    SCOPED_TRACE("[" + id + "]");
    ASSERT_NO_FATAL_FAILURE(
        expect_error(first_step(items, id), 400, "invalid_parameter",
                     "item_id must be an integer greater than or equal to 1"));
  }
  ASSERT_NO_FATAL_FAILURE(expect_error(
      first_step(items, std::string("1001\0", 5)), 400, "invalid_parameter",
      "item_id must be an integer greater than or equal to 1"));
}

TEST(Items, ReportsUnknownId) {
  const Items items = make_items();
  ASSERT_NO_FATAL_FAILURE(expect_error(first_step(items, "99999"), 404,
                                       "item_not_found",
                                       "item 99999 was not found"));
}

TEST(Items, GuidesToLoadDataWhenNothingIsLoaded) {
  EXPECT_EQ(load_failure(FakeConnection(std::vector<db::Row>{})),
            "アイテムのマスター (items) が 1 件もない。"
            "just db-load all でデータを入れてから、もう一度起動する");
  EXPECT_EQ(load_failure(FakeConnection(db::Error("failed", "42P01", false))),
            "アイテムのマスターの表 (items) がない。"
            "just db-load all でデータを入れてから、もう一度起動する");
}

TEST(Items, PassesOtherDatabaseErrorThrough) {
  FakeConnection connection(db::Error("failed", "57014", false));
  EXPECT_THROW(Items{connection}, db::Error);
}

// ワーカーに持たせる接続。このエンドポイントは DB を使わない。
std::unique_ptr<db::Connection> unused_connection() {
  return std::make_unique<FakeConnection>(
      db::Error("DB を使ってはいけない", "", false));
}

// 遅延を設定した本物のサーバー。待つのはサーバーなので、処理だけでは
// 確かめられない。
class DelayedServer {
 public:
  explicit DelayedServer(milliseconds delay)
      : injection_(random_,
                   {{"GET /items/{item_id}",
                     {.defaults = {.min_delay = delay, .max_delay = delay}}}},
                   {{std::string(server::kDatabaseTarget), {}}}),
        server_(options(), router(items_), {}, metrics_, injection_,
                unused_connection),
        thread_([this] { server_.run(); }) {}
  ~DelayedServer() {
    server_.request_stop();
    thread_.join();
  }

  DelayedServer(const DelayedServer&) = delete;
  DelayedServer& operator=(const DelayedServer&) = delete;
  DelayedServer(DelayedServer&&) = delete;
  DelayedServer& operator=(DelayedServer&&) = delete;

  // GET を 1 回送り、相手が閉じるまで読んで、ステータス行を返す。
  // 10 秒届かなければ、空を返す。
  [[nodiscard]] std::string get(const std::string& path) const {
    const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    timeval limit{};
    limit.tv_sec = 10;
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof(limit));
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(server_.load_port());
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    EXPECT_EQ(::connect(fd, reinterpret_cast<const sockaddr*>(&address),
                        sizeof(address)),
              0);
    const std::string request =
        "GET " + path + " HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n";
    EXPECT_EQ(::send(fd, request.data(), request.size(), MSG_NOSIGNAL),
              static_cast<ssize_t>(request.size()));
    std::string response;
    std::array<char, 1024> chunk{};
    ssize_t size = 0;
    while ((size = ::recv(fd, chunk.data(), chunk.size(), 0)) > 0) {
      response.append(chunk.data(), static_cast<std::size_t>(size));
    }
    ::close(fd);
    return response.substr(0, response.find("\r\n"));
  }

 private:
  static server::ServerOptions options() {
    server::ServerOptions options;
    for (auto* port : {&options.load, &options.admin}) {
      port->address = "127.0.0.1";
      port->port = 0;
    }
    options.general_workers.threads = 1;
    options.contention_workers.threads = 1;
    return options;
  }
  static server::Server::Router router(const Items& items) {
    server::Server::Router router;
    router.add("GET", "/items/{item_id}", item_handler(items));
    return router;
  }

  const Items items_ = make_items();
  metrics::Metrics metrics_;
  sim::Random random_{1};
  sim::Injection injection_;
  server::Server server_;
  std::jthread thread_;
};

TEST(ItemDelay, DelaysFoundItem) {
  constexpr milliseconds kDelay{200};
  const DelayedServer server(kDelay);
  const auto start = Clock::now();
  EXPECT_EQ(server.get("/items/1001"), "HTTP/1.1 200 OK");
  EXPECT_GE(Clock::now() - start, kDelay);
}

TEST(ItemDelay, DoesNotDelayErrors) {
  // 待つと、応答より先に、読む側の期限が来る
  const DelayedServer server(sim::kMaxDelay);
  EXPECT_EQ(server.get("/items/0"), "HTTP/1.1 400 Bad Request");
  EXPECT_EQ(server.get("/items/99999"), "HTTP/1.1 404 Not Found");
}

}  // namespace
}  // namespace ghost::master
