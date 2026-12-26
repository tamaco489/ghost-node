#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "ghost/db/connection.hpp"
#include "ghost/http/response_writer.hpp"
#include "ghost/server/handler.hpp"

namespace ghost::master {

// クエストが落とすアイテム。
struct QuestDrop {
  std::int64_t item_id;
  // 万分率 (0〜10000)
  std::int32_t probability_basis_points;
  std::int32_t min_quantity;
  std::int32_t max_quantity;
};

struct Quest {
  std::int64_t id;
  std::string name;
  std::int32_t stamina_cost;
  // item_id の昇順
  std::vector<QuestDrop> drops;
};

// クエストのマスター。
// 起動のときに 1 回だけ読み、あとは変わらない。
// 複数のスレッドから同時に読める。
// DB を変えたら、サーバーを再起動して読み直す。
class Quests {
 public:
  // quests と quest_drops の表をすべて読む。
  // 戻ったあとは、connection を使わない。
  //
  // 表がないときと 1 件もないときは、
  // データの入れ方を案内する std::runtime_error を投げる。
  // ほかの DB の失敗では ghost::db::Error をそのまま投げる。
  explicit Quests(db::Connection& connection);

  // ID の昇順
  [[nodiscard]] const std::vector<Quest>& quests() const { return quests_; }

  // クエストがなければ nullptr。指す先は、この Quests を壊すまで変わらない。
  [[nodiscard]] const Quest* find(std::int64_t id) const;

  // 全件を ID の昇順で `data` に並べた、200 の応答。
  [[nodiscard]] const http::Response& list_response() const { return list_; }

 private:
  std::vector<Quest> quests_;
  http::Response list_;
};

// クエストの一覧を返す処理を作る。DB は使わない。ETag は付けない。
// 応答は作るときにコピーするので、quests は作ったあとに壊してよい。
[[nodiscard]] server::Handler quest_list_handler(const Quests& quests);

}  // namespace ghost::master
