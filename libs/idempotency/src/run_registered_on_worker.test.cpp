#include "ghost/idempotency/run_registered_on_worker.hpp"

#include <gtest/gtest.h>

#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <variant>
#include <vector>

#include "ghost/http/json_response.hpp"

namespace ghost::idempotency {
namespace {

// 流した SQL の最初の語と、確定を順に残す接続。
class RecordingConnection final : public db::Connection {
 public:
  [[nodiscard]] std::unique_ptr<db::Transaction> begin() override {
    return std::make_unique<Transaction>(log_);
  }

  [[nodiscard]] const std::vector<std::string>& log() const { return log_; }

 private:
  class Transaction final : public db::Transaction {
   public:
    explicit Transaction(std::vector<std::string>& log) : log_(log) {}
    db::Result execute(const std::string& sql,
                       const std::vector<db::Value>& /*params*/) override {
      log_.push_back(sql.substr(0, sql.find(' ')));
      return {.rows = {}, .affected_rows = 1};
    }
    void commit() override { log_.emplace_back("COMMIT"); }

   private:
    std::vector<std::string>& log_;
  };

  std::vector<std::string> log_;
};

// 障害の結果が result のときの応答を返す。work の呼び出しは worked に残す
http::Response respond(sim::CallResult result, RecordingConnection& connection,
                       bool& worked) {
  server::Step step = run_registered_on_worker(
      server::WorkerGroup::kContention,
      {.user_id = 1, .key = "key", .attempt_id = 2},
      {.result = result, .delay = {}},
      [&worked](db::Transaction&) -> std::variant<http::Response, http::Error> {
        worked = true;
        return http::json_response(200, {{"ok", true}});
      });
  const auto& offload = std::get<server::Offload>(step.action);
  EXPECT_EQ(offload.group, server::WorkerGroup::kContention);
  server::Step last = offload.work(connection)();
  return std::get<http::Response>(last.action);
}

TEST(RunRegisteredOnWorker, SavesResponseOfWork) {
  RecordingConnection connection;
  bool worked = false;
  EXPECT_EQ(respond(sim::CallResult::kSuccess, connection, worked).status, 200);
  EXPECT_TRUE(worked);
  EXPECT_EQ(connection.log(), (std::vector<std::string>{"UPDATE", "COMMIT"}));
}

TEST(RunRegisteredOnWorker, ReleasesKeyWithoutWorkOnDatabaseFault) {
  RecordingConnection connection;
  bool worked = false;
  EXPECT_EQ(respond(sim::CallResult::kFailure, connection, worked).status, 500);
  EXPECT_FALSE(worked);
  EXPECT_EQ(connection.log(), (std::vector<std::string>{"DELETE", "COMMIT"}));
}

}  // namespace
}  // namespace ghost::idempotency
