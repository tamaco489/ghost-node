#include "ghost/shop/receipt.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include "ghost/db/error.hpp"

namespace ghost::shop {
namespace {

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

Products make_products() {
  FakeConnection connection({{"gems_120", std::int64_t{120}},
                             {"gems_600", std::int64_t{600}}});
  return Products(connection);
}

std::string body(const std::string& receipt,
                 const std::string& store = "apple") {
  return nlohmann::json({{"store", store}, {"receipt", receipt}}).dump();
}

// Error の status と code。読めていれば空。
std::string failure_of(const std::string& text) {
  const auto result = parse_receipt(text, make_products());
  const auto* error = std::get_if<http::Error>(&result);
  return error == nullptr ? ""
                          : std::to_string(error->status) + " " + error->code;
}

TEST(Products, FindsPaidGems) {
  const Products products = make_products();
  EXPECT_EQ(products.find_paid_gems("gems_120"), 120);
  EXPECT_EQ(products.find_paid_gems("gems_600"), 600);
  EXPECT_EQ(products.find_paid_gems("gems_12"), std::nullopt);
  EXPECT_EQ(products.find_paid_gems(""), std::nullopt);
}

TEST(Products, ExplainsMissingData) {
  FakeConnection empty(std::vector<db::Row>{});
  FakeConnection no_table(db::Error("missing", "42P01", false));
  for (FakeConnection* connection : {&empty, &no_table}) {
    try {
      const Products products(*connection);
      ADD_FAILURE() << "商品がないのに、作れた";
    } catch (const std::runtime_error& error) {
      EXPECT_NE(std::string(error.what()).find("just db-load"),
                std::string::npos)
          << error.what();
    }
  }
}

TEST(Products, PassesOtherDatabaseErrors) {
  FakeConnection connection(db::Error("denied", "42501", false));
  EXPECT_THROW(const Products products(connection), db::Error);
}

TEST(ParseReceipt, SplitsAtFirstColon) {
  // 256 文字ちょうど
  const std::string longest = "gems_600:" + std::string(247, '~');
  for (const auto& [text, store, product_id, paid_gems] :
       {std::tuple{std::string("gems_120:!"), "apple", "gems_120", 120},
        std::tuple{std::string("gems_600:a:b:"), "google", "gems_600", 600},
        std::tuple{longest, "google", "gems_600", 600}}) {
    SCOPED_TRACE(text);
    const auto result = parse_receipt(body(text, store), make_products());
    ASSERT_TRUE(std::holds_alternative<Receipt>(result));
    const auto& receipt = std::get<Receipt>(result);
    EXPECT_EQ(receipt.store, store);
    EXPECT_EQ(receipt.receipt, text);
    EXPECT_EQ(receipt.product_id, product_id);
    EXPECT_EQ(receipt.paid_gems, paid_gems);
  }
}

TEST(ParseReceipt, RejectsInvalidBody) {
  for (const std::string& text :
       {std::string(), std::string("[]"), std::string(R"({"store":"apple"})"),
        std::string(R"({"receipt":"gems_120:a"})"),
        std::string(R"({"store":1,"receipt":"gems_120:a"})"),
        body("gems_120:a", "Apple"), body("gems_120:a", ""), body(""),
        body("gems_120:a b"), body("gems_120:\x7f"), body("gems_120:あ"),
        body("gems_120:" + std::string(248, 'a'))}) {
    SCOPED_TRACE(text);
    EXPECT_EQ(failure_of(text), "400 invalid_parameter");
  }
}

TEST(ParseReceipt, RejectsReceiptOfNoProduct) {
  for (const std::string receipt :
       {"gems_120", "gems_120:", ":a", ":", "gems_121:a", "GEMS_120:a"}) {
    SCOPED_TRACE(receipt);
    EXPECT_EQ(failure_of(body(receipt)), "422 invalid_receipt");
  }
}

}  // namespace
}  // namespace ghost::shop
