#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "ghost/db/connection.hpp"
#include "ghost/http/response_writer.hpp"
#include "ghost/master/version.hpp"
#include "ghost/server/handler.hpp"

namespace ghost::master {

// アイテムの、処理で使う値。
struct Item {
  // 1〜5
  std::int32_t rarity;
  // 1 つの枠に持てる数。1 なら、1 個ずつ別の枠になる
  std::int32_t max_stack;
  // 1 個使うと回復するスタミナ。消費アイテム (consumable) だけが持つ
  std::optional<std::int32_t> stamina_recovery;
};

// アイテムのマスター。
// 起動のときに 1 回だけ読み、あとは変わらない。
// 複数のスレッドから同時に読める。
// DB を変えたら、サーバーを再起動して読み直す。
class Items {
 public:
  using IdsByCategory =
      std::map<std::string, std::vector<std::int64_t>, std::less<>>;

  // items の表をすべて読む。戻ったあとは、connection を使わない。
  //
  // 表がないときと 1 件もないときは、
  // データの入れ方を案内する std::runtime_error を投げる。
  // ほかの DB の失敗では ghost::db::Error をそのまま投げる。
  explicit Items(db::Connection& connection);

  // あるはずのアイテムを返す。指す先は find と同じ。
  // なければ、missing を文にした std::runtime_error を投げる。
  [[nodiscard]] const Item& get(std::int64_t id,
                                std::string_view missing) const;

  // アイテムがなければ nullptr。指す先は、この Items を壊すまで変わらない。
  [[nodiscard]] const Item* find(std::int64_t id) const;

  // アイテムを 1 件返すときの、本文まで組み立てた 200 の応答。
  // アイテムがなければ nullptr。
  // 指す先は、この Items を壊すまで変わらない。
  [[nodiscard]] const http::Response* find_response(std::int64_t id) const;

  // 全件を ID の昇順で `data` に並べた、200 の応答。ETag は付いていない。
  [[nodiscard]] const http::Response& list_response() const { return list_; }

  // 種類ごとの、アイテムの ID の昇順の一覧。
  // weapon、armor、material、consumable の 4 つを必ず持つ。
  // アイテムがない種類は空になる。ほかの種類は持たない。
  [[nodiscard]] const IdsByCategory& ids_by_category() const {
    return ids_by_category_;
  }

 private:
  std::unordered_map<std::int64_t, Item> items_;
  std::unordered_map<std::int64_t, http::Response> responses_;
  http::Response list_;
  IdsByCategory ids_by_category_{
      {"weapon", {}}, {"armor", {}}, {"material", {}}, {"consumable", {}}};
};

// アイテムの一覧を返す処理を作る。DB は使わない。
//
// ETag は、マスターのバージョンを引用符で囲んだ値。
// If-None-Match が一致すれば、同じ ETag を付けた、本文のない 304 を返す。
// 注入した遅延は、200 と 304 のどちらでも待つ。
//
// 応答は作るときにコピーするので、items と version は作ったあとに壊してよい。
[[nodiscard]] server::Handler item_list_handler(const Items& items,
                                                const Version& version);

// パスの変数 item_id のアイテムを 1 件返す処理を作る。DB は使わない。
// 注入した遅延を待つのは、200 を返すときだけ。
//
// items は参照を持ち続けるので、処理を登録した Server より長く生かす。
[[nodiscard]] server::Handler item_handler(const Items& items);
server::Handler item_handler(const Items&& items) = delete;

}  // namespace ghost::master
