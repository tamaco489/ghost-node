#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "ghost/db/connection.hpp"
#include "ghost/server/handler.hpp"
#include "ghost/sim/clock.hpp"

namespace ghost::notice {

struct Notice {
  std::int64_t id;
  std::string title;
  std::string body;
  // この時刻ちょうどから公開する。ミリ秒より下は切り捨てる
  sim::Clock::TimePoint published_at;
};

// お知らせ。
// 起動のときに 1 回だけ読み、あとは変わらないので、
// 複数のスレッドから同時に読める。
// DB を変えたら、サーバーを再起動して読み直す。
class Notices {
 public:
  // notices の表をすべて読む。戻ったあとは、connection を使わない。
  //
  // 表がないときと 1 件もないときは、
  // データの入れ方を案内する std::runtime_error を投げる。
  // ほかの DB の失敗では ghost::db::Error をそのまま投げる。
  explicit Notices(db::Connection& connection);

  // 公開前も含む全件。公開時刻の降順で、同じなら ID の降順
  [[nodiscard]] const std::vector<Notice>& notices() const { return notices_; }

 private:
  std::vector<Notice> notices_;
};

// 公開中のお知らせの一覧を返す処理を作る。DB は使わない。
// 公開中かは、注入した遅延を待つ前の clock の時刻で決める。
//
// ETag は、応答の本文の SHA-256 の先頭 12 桁を引用符で囲んだ値。
// If-None-Match が一致すれば、同じ ETag を付けた、本文のない 304 を返す。
// 注入した遅延は、200 と 304 のどちらでも待つ。
//
// notices と clock は参照を持ち続けるので、
// 処理を登録した Server より長く生かす。
[[nodiscard]] server::Handler notice_list_handler(const Notices& notices,
                                                  const sim::Clock& clock);
server::Handler notice_list_handler(const Notices&& notices,
                                    const sim::Clock& clock) = delete;
server::Handler notice_list_handler(const Notices& notices,
                                    const sim::Clock&& clock) = delete;

}  // namespace ghost::notice
