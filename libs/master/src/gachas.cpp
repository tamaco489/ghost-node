#include "ghost/master/gachas.hpp"

#include <chrono>
#include <string_view>

#include "ghost/db/error.hpp"
#include "ghost/master/no_data.hpp"

namespace ghost::master {
namespace {

// DOC: https://www.postgresql.org/docs/18/errcodes-appendix.html
constexpr std::string_view kUndefinedTable = "42P01";

struct Rows {
  db::Result gachas;
  db::Result items;
};

// 2 つの表を同じトランザクションで読む。
Rows read_rows(db::Connection& connection) {
  const auto transaction = connection.begin();
  try {
    // 同じ乱数から同じアイテムが出るように、中身の順を決める
    Rows rows{.gachas = transaction->execute(
                  "SELECT id, starts_at, ends_at, price_single, price_ten "
                  "FROM gachas",
                  {}),
              .items = transaction->execute(
                  "SELECT gacha_id, item_id, probability FROM gacha_items "
                  "ORDER BY gacha_id, item_id",
                  {})};
    transaction->commit();
    return rows;
  } catch (const db::Error& error) {
    if (error.sqlstate() == kUndefinedTable) {
      throw_no_data("ガチャのマスターの表 (gachas、gacha_items) がない");
    }
    throw;
  }
}

sim::Clock::TimePoint read_time(const db::Value& value) {
  return std::chrono::floor<sim::Clock::TimePoint::duration>(
      value.get<db::Timestamp>());
}

}  // namespace

Gachas::Gachas(db::Connection& connection) {
  const Rows rows = read_rows(connection);
  if (rows.gachas.rows.empty()) {
    throw_no_data("ガチャのマスター (gachas) が 1 件もない");
  }
  gachas_.reserve(rows.gachas.rows.size());
  for (const db::Row& row : rows.gachas.rows) {
    const auto id = row.at(0).get<std::int64_t>();
    gachas_.emplace(id, Gacha{.id = id,
                              .starts_at = read_time(row.at(1)),
                              .ends_at = read_time(row.at(2)),
                              .price_single = row.at(3).get<std::int64_t>(),
                              .price_ten = row.at(4).get<std::int64_t>(),
                              .items = {}});
  }
  for (const db::Row& row : rows.items.rows) {
    const auto found = gachas_.find(row.at(0).get<std::int64_t>());
    if (found == gachas_.end()) {
      // 親のない中身は、SQL を生成するときに弾かれている。読み飛ばす
      continue;
    }
    found->second.items.push_back(
        {.item_id = row.at(1).get<std::int64_t>(),
         .probability_basis_points = row.at(2).get<std::int32_t>()});
  }
  for (const auto& [id, gacha] : gachas_) {
    std::int64_t total = 0;
    for (const GachaItem& item : gacha.items) {
      total += item.probability_basis_points;
    }
    if (total != kGachaProbabilityTotal) {
      throw_no_data(
          "ガチャの中身 (gacha_items) の確率の合計が 10000 にならない");
    }
  }
}

const Gacha* Gachas::find(std::int64_t id) const {
  const auto found = gachas_.find(id);
  return found == gachas_.end() ? nullptr : &found->second;
}

}  // namespace ghost::master
