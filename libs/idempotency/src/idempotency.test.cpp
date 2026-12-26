#include "ghost/idempotency/idempotency.hpp"

#include <gtest/gtest.h>

#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "ghost/db/error.hpp"

namespace ghost::idempotency {
namespace {

// どの SQL も、渡した SQLSTATE で失敗する接続。
class FailingConnection final : public db::Connection {
 public:
  explicit FailingConnection(std::string sqlstate)
      : sqlstate_(std::move(sqlstate)) {}

  [[nodiscard]] std::unique_ptr<db::Transaction> begin() override {
    return std::make_unique<FailingTransaction>(sqlstate_);
  }

 private:
  class FailingTransaction final : public db::Transaction {
   public:
    explicit FailingTransaction(std::string sqlstate)
        : sqlstate_(std::move(sqlstate)) {}
    db::Result execute(
      const std::string& /*sql*/,
      const std::vector<db::Value>& /*params*/
    ) override {
      throw db::Error("failed", sqlstate_, false);
    }
    void commit() override { ADD_FAILURE() << "失敗したのに確定した"; }

   private:
    const std::string sqlstate_;
  };

  const std::string sqlstate_;
};

TEST(IdempotencyStartup, ExplainsHowToLoadDataWithoutTable) {
  FailingConnection connection("42P01");
  try {
    discard_unfinished(connection);
    FAIL() << "例外を投げない";
  } catch (const std::runtime_error& error) {
    EXPECT_NE(
      std::string(error.what()).find("just db-load all"), std::string::npos
    ) << error.what();
  }
}

TEST(IdempotencyStartup, KeepsOtherDatabaseErrors) {
  FailingConnection connection("55P03");
  EXPECT_THROW(discard_unfinished(connection), db::Error);
}

TEST(IdempotencyRegistration, RejectsInvalidKeyWithoutDatabase) {
  FailingConnection connection("55P03");
  const std::unique_ptr<db::Transaction> transaction = connection.begin();
  for (const std::string& key : {std::string(), std::string("a b")}) {
    SCOPED_TRACE(key);
    const std::variant<Registration, http::Error> result =
      register_key(*transaction, 1, key, {}, {});
    const auto* error = std::get_if<http::Error>(&result);
    ASSERT_NE(error, nullptr);
    EXPECT_EQ(error->status, 400);
    EXPECT_EQ(error->code, "invalid_parameter");
  }
}

}  // namespace
}  // namespace ghost::idempotency
