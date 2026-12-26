#include "ghost/db/loaded_table.hpp"

#include <gtest/gtest.h>

#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "ghost/db/error.hpp"

namespace ghost::db {
namespace {

// どの SQL も、渡した SQLSTATE で失敗するトランザクション。
class FailingTransaction final : public Transaction {
 public:
  explicit FailingTransaction(std::string sqlstate)
      : sqlstate_(std::move(sqlstate)) {}
  Result execute(const std::string& /*sql*/,
                 const std::vector<Value>& /*params*/) override {
    throw Error("failed", sqlstate_, false);
  }
  void commit() override {}

 private:
  const std::string sqlstate_;
};

TEST(ExecuteOnLoadedTable, ExplainsHowToLoadDataWithoutTable) {
  FailingTransaction transaction("42P01");
  try {
    static_cast<void>(
        execute_on_loaded_table(transaction, "SELECT 1", "表がない"));
    FAIL() << "例外を投げない";
  } catch (const std::runtime_error& error) {
    EXPECT_EQ(std::string(error.what()),
              "表がない。just db-load all でデータを入れてから、"
              "もう一度起動する");
  }
}

TEST(ExecuteOnLoadedTable, KeepsOtherDatabaseErrors) {
  FailingTransaction transaction("55P03");
  EXPECT_THROW(
      static_cast<void>(execute_on_loaded_table(transaction, "SELECT 1", "x")),
      Error);
}

}  // namespace
}  // namespace ghost::db
