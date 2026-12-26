#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>

#include "ghost/db/connection.hpp"

namespace ghost::shop {

// 有償ジェムの商品。
// 起動のときに 1 回だけ読み、あとは変わらないので、
// 複数のスレッドから同時に読める。
// DB を変えたら、サーバーを再起動して読み直す。
class Products {
 public:
  // products の表をすべて読む。戻ったあとは、connection を使わない。
  //
  // 表がないときと 1 件もないときは、
  // データの入れ方を案内する std::runtime_error を投げる。
  // ほかの DB の失敗では ghost::db::Error をそのまま投げる。
  explicit Products(db::Connection& connection);

  // 購入で増える有償ジェムの数。商品がなければ nullopt を返す。
  [[nodiscard]] std::optional<std::int64_t> find_paid_gems(
    std::string_view product_id
  ) const;

 private:
  std::map<std::string, std::int64_t, std::less<>> paid_gems_;
};

}  // namespace ghost::shop
