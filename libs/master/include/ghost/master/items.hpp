#pragma once

#include <cstdint>
#include <unordered_map>

#include "ghost/db/connection.hpp"
#include "ghost/http/response_writer.hpp"
#include "ghost/server/handler.hpp"

namespace ghost::master {

// アイテムのマスター。起動のときに 1 回だけ読み、あとは変わらないので、複数の
// スレッドから同時に読める。DB を変えたら、サーバーを再起動して読み直す。
class Items {
 public:
  // items の表をすべて読む。戻ったあとは、connection を使わない。
  //
  // 表がないときと 1 件もないときは、データの入れ方を案内する
  // std::runtime_error を投げる。ほかの DB の失敗では ghost::db::Error を
  // そのまま投げる。
  explicit Items(db::Connection& connection);

  // アイテムを 1 件返すときの、本文まで組み立てた 200 の応答。アイテムが
  // なければ nullptr。指す先は、この Items を壊すまで変わらない。
  [[nodiscard]] const http::Response* find_response(std::int64_t id) const;

 private:
  std::unordered_map<std::int64_t, http::Response> responses_;
};

// パスの変数 item_id のアイテムを 1 件返す処理を作る。DB は使わない。
// 注入した遅延を待つのは、200 を返すときだけ。
//
// items は参照を持ち続けるので、処理を登録した Server より長く生かす。
[[nodiscard]] server::Handler item_handler(const Items& items);
server::Handler item_handler(const Items&& items) = delete;

}  // namespace ghost::master
