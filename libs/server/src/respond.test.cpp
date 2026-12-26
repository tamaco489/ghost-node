#include "ghost/server/respond.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <variant>
#include <vector>

namespace ghost::server {
namespace {

// 確定したかを覚える接続。SQL は流さない。
class CommitConnection final : public db::Connection {
 public:
  [[nodiscard]] std::unique_ptr<db::Transaction> begin() override {
    return std::make_unique<Transaction>(committed_);
  }

  [[nodiscard]] bool committed() const { return committed_; }

 private:
  class Transaction final : public db::Transaction {
   public:
    explicit Transaction(bool& committed) : committed_(committed) {}
    db::Result execute(
      const std::string& /*sql*/,
      const std::vector<db::Value>& /*params*/
    ) override {
      return {};
    }
    void commit() override { committed_ = true; }

   private:
    bool& committed_;
  };

  bool committed_ = false;
};

using Outcome = std::variant<int, http::Error>;

// work が outcome を返すときの、応答のステータス。
// then は、値をそのままステータスにする
int status_of(const Outcome& outcome, CommitConnection& connection) {
  const Offload offload = on_transaction(
    WorkerGroup::kGeneral,
    [outcome](db::Transaction&) -> Outcome { return outcome; },
    [](int status) { return http::Response{.status = status}; }
  );
  Step last = offload.work(connection)();
  return std::get<http::Response>(last.action).status;
}

TEST(OnTransaction, CommitsValueAndPassesItToThen) {
  CommitConnection connection;
  EXPECT_EQ(status_of(201, connection), 201);
  EXPECT_TRUE(connection.committed());
}

TEST(OnTransaction, RespondsErrorWithoutCommit) {
  CommitConnection connection;
  EXPECT_EQ(
    status_of(
      http::Error{.status = 409, .code = "x", .message = "x"}, connection
    ),
    409
  );
  EXPECT_FALSE(connection.committed());
}

TEST(ParsePathId, ReadsIdOrRejectsIt) {
  Exchange exchange;
  exchange.parameters = {{"item_id", "12"}};
  const std::variant<std::int64_t, http::Error> read =
    parse_path_id(exchange, "item_id");
  EXPECT_EQ(std::get<std::int64_t>(read), 12);

  exchange.parameters = {{"item_id", "x"}};
  const std::variant<std::int64_t, http::Error> rejected =
    parse_path_id(exchange, "item_id");
  const auto* error = std::get_if<http::Error>(&rejected);
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->status, 400);
  EXPECT_NE(error->message.find("item_id"), std::string::npos)
    << error->message;
}

TEST(RespondAfterDelay, WaitsBeforeResponse) {
  const ExchangePtr exchange = std::make_shared<Exchange>();
  Step step =
    respond_after_delay(exchange, http::Response{.status = 201}, /*units=*/2);
  auto* wait = std::get_if<Wait>(&step.action);
  ASSERT_NE(wait, nullptr);
  EXPECT_EQ(wait->delay, std::chrono::milliseconds{0});
  Step last = wait->next();
  EXPECT_EQ(std::get<http::Response>(last.action).status, 201);
}

}  // namespace
}  // namespace ghost::server
