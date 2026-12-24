#include "ghost/db/connection.hpp"

#include <arpa/inet.h>
#include <gtest/gtest.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "ghost/db/error.hpp"

namespace ghost::db {
namespace {

constexpr const char* kPassword = "secret-password";

ConnectionOptions make_options() {
  return {.host = "127.0.0.1",
          .user = "user",
          .password = kPassword,
          .database = "database"};
}

// ポートを確保するが、接続を受け付ける処理はしない。listen するまでは
// つながらず、したあとはつながるだけで返事をしない。
class SilentServer {
 public:
  SilentServer() : fd_(::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0)) {
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t size = sizeof(address);
    auto* generic = reinterpret_cast<sockaddr*>(&address);
    EXPECT_EQ(::bind(fd_, generic, size), 0);
    EXPECT_EQ(::getsockname(fd_, generic, &size), 0);
    port_ = ntohs(address.sin_port);
  }
  ~SilentServer() { ::close(fd_); }

  SilentServer(const SilentServer&) = delete;
  SilentServer& operator=(const SilentServer&) = delete;
  SilentServer(SilentServer&&) = delete;
  SilentServer& operator=(SilentServer&&) = delete;

  void listen() const { EXPECT_EQ(::listen(fd_, 1), 0); }
  [[nodiscard]] std::uint16_t port() const { return port_; }

 private:
  int fd_;
  std::uint16_t port_ = 0;
};

void expect_connect_failure(const ConnectionOptions& options,
                            const std::string& reason) {
  try {
    (void)connect(options);
    ADD_FAILURE() << "接続できた";
  } catch (const Error& error) {
    const std::string message = error.what();
    EXPECT_TRUE(error.connection_lost());
    EXPECT_NE(message.find(reason), std::string::npos) << message;
    EXPECT_NE(message.find(std::to_string(options.port)), std::string::npos)
        << message;
    EXPECT_EQ(message.find(kPassword), std::string::npos) << message;
  }
}

TEST(ConnectTest, RejectsMissingOptions) {
  const auto expect_rejected = [](const char* name, const auto& change) {
    SCOPED_TRACE(name);
    ConnectionOptions options = make_options();
    change(options);
    EXPECT_THROW((void)connect(options), std::invalid_argument);
  };
  expect_rejected("host", [](auto& options) { options.host = ""; });
  expect_rejected("port", [](auto& options) { options.port = 0; });
  expect_rejected("user", [](auto& options) { options.user = ""; });
  expect_rejected("password", [](auto& options) { options.password = ""; });
  expect_rejected("database", [](auto& options) { options.database = ""; });
  expect_rejected("connect_timeout", [](auto& options) {
    options.connect_timeout = std::chrono::seconds{0};
  });
}

TEST(ConnectTest, ReportsUnreachableServer) {
  const SilentServer server;
  ConnectionOptions options = make_options();
  options.port = server.port();

  expect_connect_failure(options, "サーバーに届かない");
}

TEST(ConnectTest, GivesUpWhenServerDoesNotRespond) {
  const SilentServer server;
  server.listen();
  ConnectionOptions options = make_options();
  options.port = server.port();
  options.connect_timeout = std::chrono::seconds{2};

  const auto start = std::chrono::steady_clock::now();
  expect_connect_failure(options, "時間内に応答がない");
  const auto elapsed = std::chrono::steady_clock::now() - start;

  // libpq は、上限より少し早く諦めることがある
  EXPECT_GE(elapsed, options.connect_timeout - std::chrono::milliseconds{100});
  EXPECT_LT(elapsed, std::chrono::seconds{20});
}

// 使う側が、libpq なしで偽物を作れることを確かめる。
class FakeTransaction : public Transaction {
 public:
  Result execute(const std::string&,
                 const std::vector<Value>& params) override {
    return {.rows = {{params.at(0), "apple"}}, .affected_rows = 1};
  }
  void commit() override {}
};

class FakeConnection : public Connection {
 public:
  std::unique_ptr<Transaction> begin() override {
    return std::make_unique<FakeTransaction>();
  }
};

TEST(ConnectionTest, CanBeReplacedWithFake) {
  FakeConnection fake;
  Connection& connection = fake;

  const auto transaction = connection.begin();
  const Result result = transaction->execute("SELECT $1, name", {7});
  transaction->commit();

  EXPECT_EQ(result.rows.at(0).at(0).get<std::int32_t>(), 7);
  EXPECT_EQ(result.rows.at(0).at(1).get<std::string>(), "apple");
}

}  // namespace
}  // namespace ghost::db
