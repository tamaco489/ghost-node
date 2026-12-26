#include "ghost/user/profile.hpp"

#include <arpa/inet.h>
#include <gtest/gtest.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <memory>
#include <nlohmann/json.hpp>
#include <semaphore>
#include <string>
#include <thread>
#include <variant>
#include <vector>

#include "ghost/db/connection.hpp"
#include "ghost/metrics/metrics.hpp"
#include "ghost/server/server.hpp"
#include "ghost/sim/injection.hpp"
#include "ghost/sim/random.hpp"

namespace ghost::user {
namespace {

using std::chrono::milliseconds;
using Clock = std::chrono::steady_clock;

// 待ちが終わらないときに、テストを失敗させるまでの時間
constexpr std::chrono::seconds kGuard{10};

constexpr sim::Clock::TimePoint kNow =
  std::chrono::sys_days{std::chrono::year{2026} / 1 / 2};

// どのユーザーも認証を通る。
// ただし kExpired は期限が切れていて、kDeleted は、認証のあとに行がなくなる。
constexpr std::int64_t kValid = 1;
constexpr std::int64_t kExpired = 2;
constexpr std::int64_t kDeleted = 3;

std::string token_of(std::int64_t user_id) {
  return "user-" + std::to_string(user_id);
}

class FixedClock final : public sim::Clock {
 public:
  [[nodiscard]] TimePoint now() const override { return kNow; }
};

class FakeConnection final : public db::Connection {
 public:
  // 確定するたびに、committed を 1 つ増やす。
  explicit FakeConnection(std::counting_semaphore<>& committed)
      : committed_(committed) {}

  [[nodiscard]] std::unique_ptr<db::Transaction> begin() override {
    return std::make_unique<FakeTransaction>(committed_);
  }

 private:
  class FakeTransaction final : public db::Transaction {
   public:
    explicit FakeTransaction(std::counting_semaphore<>& committed)
        : committed_(committed) {}

    db::Result execute(
      const std::string& sql,
      const std::vector<db::Value>& params
    ) override {
      const auto user_id = params.at(0).get<std::int64_t>();
      if (sql.find("access_token_expires_at") != std::string::npos) {
        return {
          .rows = {{user_id == kExpired ? kNow : kNow + milliseconds{1}}}
        };
      }
      if (user_id == kDeleted) {
        return {};
      }
      return {.rows = {{"test", 1, kNow}}};
    }
    void commit() override { committed_.release(); }

   private:
    std::counting_semaphore<>& committed_;
  };

  std::counting_semaphore<>& committed_;
};

TEST(Profile, RejectsUserDeletedAfterAuthentication) {
  const FixedClock clock;
  auto exchange = std::make_shared<server::Exchange>();
  exchange->request.headers = {
    {"Authorization", "Bearer " + token_of(kDeleted)}
  };
  const server::Step first = profile_handler(clock)(exchange);
  const auto* offload = std::get_if<server::Offload>(&first.action);
  ASSERT_NE(offload, nullptr);
  EXPECT_EQ(offload->group, server::WorkerGroup::kGeneral);

  std::counting_semaphore<> committed{0};
  FakeConnection connection(committed);
  const server::Step last = offload->work(connection)();
  const auto* response = std::get_if<http::Response>(&last.action);
  ASSERT_NE(response, nullptr);
  EXPECT_EQ(response->status, 401);
  EXPECT_EQ(
    nlohmann::json::parse(response->body)["error"]["code"], "unauthorized"
  );
}

// token を付けて、プロフィールの GET を送った接続。
class PendingRequest {
 public:
  PendingRequest(std::uint16_t port, const std::string& token)
      : fd_(::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0)) {
    timeval limit{};
    limit.tv_sec = kGuard.count();
    ::setsockopt(fd_, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof(limit));
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    EXPECT_EQ(
      ::connect(
        fd_, reinterpret_cast<const sockaddr*>(&address), sizeof(address)
      ),
      0
    );
    const std::string request =
      "GET /me HTTP/1.1\r\nHost: test\r\nConnection: close\r\n"
      "Authorization: Bearer " +
      token + "\r\n\r\n";
    EXPECT_EQ(
      ::send(fd_, request.data(), request.size(), MSG_NOSIGNAL),
      static_cast<ssize_t>(request.size())
    );
  }
  ~PendingRequest() { ::close(fd_); }

  PendingRequest(const PendingRequest&) = delete;
  PendingRequest& operator=(const PendingRequest&) = delete;
  PendingRequest(PendingRequest&&) = delete;
  PendingRequest& operator=(PendingRequest&&) = delete;

  // 応答も切断も、まだ届いていないか。
  [[nodiscard]] bool is_waiting() const {
    char byte = 0;
    return ::recv(fd_, &byte, 1, MSG_PEEK | MSG_DONTWAIT) < 0 &&
           errno == EAGAIN;
  }

  // 相手が閉じるまで読み、ステータス行を返す。
  // 期限までに届かなければ、空を返す。
  [[nodiscard]] std::string status_line() const {
    std::string response;
    std::array<char, 1024> chunk{};
    ssize_t size = 0;
    while ((size = ::recv(fd_, chunk.data(), chunk.size(), 0)) > 0) {
      response.append(chunk.data(), static_cast<std::size_t>(size));
    }
    return response.substr(0, response.find("\r\n"));
  }

 private:
  int fd_;
};

// 遅延を設定し、一般のワーカーを 1 本だけにした本物のサーバー。
// 待つのはサーバーなので、処理だけでは確かめられない。
class DelayedServer {
 public:
  explicit DelayedServer(milliseconds delay)
      : injection_(
          random_,
          {{"GET /me", {.defaults = {.min_delay = delay, .max_delay = delay}}}},
          {{std::string(server::kDatabaseTarget), {}}}
        ),
        server_(
          options(),
          router(clock_),
          {},
          metrics_,
          injection_,
          [this] { return std::make_unique<FakeConnection>(committed_); }
        ),
        thread_([this] { server_.run(); }) {}
  ~DelayedServer() {
    server_.request_stop();
    thread_.join();
  }

  DelayedServer(const DelayedServer&) = delete;
  DelayedServer& operator=(const DelayedServer&) = delete;
  DelayedServer(DelayedServer&&) = delete;
  DelayedServer& operator=(DelayedServer&&) = delete;

  [[nodiscard]] std::uint16_t port() const { return server_.load_port(); }

  // まだ待っていない 1 件が確定するのを待つ。しなければ false を返す。
  [[nodiscard]] bool wait_committed() {
    return committed_.try_acquire_for(kGuard);
  }

 private:
  static server::ServerOptions options() {
    server::ServerOptions options;
    for (net::TcpServerOptions* port : {&options.load, &options.admin}) {
      port->address = "127.0.0.1";
      port->port = 0;
    }
    options.general_workers.threads = 1;
    options.contention_workers.threads = 1;
    // 遅延を待っているリクエストを残したまま止める
    options.stop_timeout = milliseconds{100};
    return options;
  }
  static server::Server::Router router(const sim::Clock& clock) {
    server::Server::Router router;
    router.add("GET", "/me", profile_handler(clock));
    return router;
  }

  const FixedClock clock_;
  std::counting_semaphore<> committed_{0};
  metrics::Metrics metrics_;
  sim::Random random_{1};
  sim::Injection injection_;
  server::Server server_;
  std::jthread thread_;
};

TEST(ProfileDelay, DelaysProfile) {
  constexpr milliseconds kDelay{200};
  const DelayedServer server(kDelay);
  const Clock::time_point start = Clock::now();
  EXPECT_EQ(
    PendingRequest(server.port(), token_of(kValid)).status_line(),
    "HTTP/1.1 200 OK"
  );
  EXPECT_GE(Clock::now() - start, kDelay);
}

TEST(ProfileDelay, KeepsWorkerFreeAndDoesNotDelayErrors) {
  DelayedServer server(sim::kMaxDelay);
  const PendingRequest delayed(server.port(), token_of(kValid));
  ASSERT_TRUE(server.wait_committed());

  // 1 本だけのワーカーで認証する。
  // ワーカーが遅延を待っているか、401 も待つと、
  // 応答より先に、読む側の期限が来る
  for (const std::int64_t user_id : {kExpired, kDeleted}) {
    SCOPED_TRACE(user_id);
    EXPECT_EQ(
      PendingRequest(server.port(), token_of(user_id)).status_line(),
      "HTTP/1.1 401 Unauthorized"
    );
  }
  EXPECT_TRUE(delayed.is_waiting());
}

}  // namespace
}  // namespace ghost::user
