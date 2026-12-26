#include "ghost/room/room.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <functional>
#include <latch>
#include <map>
#include <memory>
#include <nlohmann/json.hpp>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "ghost/db/connection.hpp"
#include "ghost/db/error.hpp"
#include "ghost/server/endpoint_injection.hpp"
#include "ghost/sim/injection.hpp"
#include "ghost/sim/random.hpp"

namespace ghost::room {
namespace {

using namespace std::chrono_literals;

constexpr sim::Clock::TimePoint kStart = std::chrono::sys_days{2026y / 1 / 1};
constexpr sim::Clock::TimePoint kEnd = std::chrono::sys_days{2027y / 1 / 1};

constexpr std::int64_t kUsers = 100;
// 同時に参加するスレッドの数。
// 1 本ずつ接続するので、
// PostgreSQL の既定の max_connections (100) より十分に少なくする
constexpr std::int64_t kJoiners = 40;

const std::string kAddress = "game-01.example.internal:7777";

class FixedClock final : public sim::Clock {
 public:
  [[nodiscard]] TimePoint now() const override { return kStart + 1ms; }
};

std::string environment(const char* name) {
  // NOLINTNEXTLINE(concurrency-mt-unsafe): 環境変数を書き換える処理がない
  const char* value = std::getenv(name);
  if (value == nullptr) {
    throw std::runtime_error(std::string(name) +
                             " がない。just test-db で動かす");
  }
  return value;
}

std::unique_ptr<db::Connection> connect() {
  return db::connect({.host = environment("GHOST_TEST_DB_HOST"),
                      .user = environment("GHOST_TEST_DB_USER"),
                      .password = environment("GHOST_TEST_DB_PASSWORD"),
                      .database = environment("GHOST_TEST_SCHEMA_DB_NAME")});
}

std::string code_of(const std::variant<Room, http::Error>& result) {
  const auto* error = std::get_if<http::Error>(&result);
  return error == nullptr ? "" : error->code;
}

class RoomDatabaseTest : public ::testing::Test {
 protected:
  // ユーザーは 1 から kUsers まで。名前は "user-<番号>"
  void SetUp() override {
    run("TRUNCATE users, rooms, room_members", {});
    run("INSERT INTO users (id, name, level, created_at, "
        "access_token_expires_at, refresh_token_expires_at) "
        "SELECT i, 'user-' || i, 1, $1, $2, $2 FROM generate_series(1, $3) "
        "AS i",
        {kStart, kEnd, kUsers});
  }

  db::Result run(const std::string& sql, const std::vector<db::Value>& params) {
    const auto transaction = connection_->begin();
    db::Result result = transaction->execute(sql, params);
    transaction->commit();
    return result;
  }

  // 成功したときだけ確定する
  static std::variant<Room, http::Error> finish(
      db::Transaction& transaction, std::variant<Room, http::Error> result) {
    if (std::holds_alternative<Room>(result)) {
      transaction.commit();
    }
    return result;
  }

  std::variant<Room, http::Error> create(std::int64_t owner,
                                         std::int32_t capacity) {
    const auto transaction = connection_->begin();
    return finish(*transaction,
                  create_room(*transaction, owner, capacity, kAddress, clock_));
  }

  // 作ったルームの番号を返す
  std::int64_t create_id(std::int64_t owner, std::int32_t capacity) {
    const auto result = create(owner, capacity);
    if (const auto* room = std::get_if<Room>(&result)) {
      return room->id;
    }
    ADD_FAILURE() << "作れない: " << code_of(result);
    return 0;
  }

  std::variant<Room, http::Error> join_room(
      db::Connection& connection, std::int64_t id, std::int64_t user_id,
      const std::function<void()>& wait_in_lock = [] {}) {
    const auto transaction = connection.begin();
    return finish(*transaction,
                  join(*transaction, id, user_id, clock_, wait_in_lock));
  }

  std::variant<Room, http::Error> join_room(std::int64_t id,
                                            std::int64_t user_id) {
    return join_room(*connection_, id, user_id);
  }

  // 1 行目の bigint の列を読む。
  // int の列と count() 以外の結果は、bigint に変えてから渡す
  std::int64_t integer(const std::string& sql,
                       const std::vector<db::Value>& params) {
    return run(sql, params).rows.at(0).at(0).get<std::int64_t>();
  }

  std::int64_t member_rows(std::int64_t id) {
    return integer("SELECT count(*) FROM room_members WHERE room_id = $1",
                   {id});
  }

  std::int64_t member_count(std::int64_t id) {
    return integer("SELECT member_count::bigint FROM rooms WHERE id = $1",
                   {id});
  }

  std::int64_t rooms() { return integer("SELECT count(*) FROM rooms", {}); }

  std::unique_ptr<db::Connection> connection_ = connect();
  FixedClock clock_;
};

TEST_F(RoomDatabaseTest, CreatesJoinsAndReadsState) {
  const auto created = create(7, 3);
  const auto& room = std::get<Room>(created);
  EXPECT_GT(room.id, 0);
  EXPECT_EQ(room.owner_user_id, 7);
  EXPECT_EQ(room.capacity, 3);
  EXPECT_EQ(room.server_address, kAddress);
  EXPECT_TRUE(room.created_at == kStart + 1ms);
  ASSERT_EQ(room.members.size(), 1U);
  EXPECT_EQ(room.members.at(0).user_id, 7);
  EXPECT_EQ(room.members.at(0).name, "user-7");
  EXPECT_EQ(member_count(room.id), 1);

  const auto joined = join_room(room.id, 3);
  ASSERT_EQ(code_of(joined), "");
  // 同じ日時なので、user_id の昇順
  ASSERT_EQ(std::get<Room>(joined).members.size(), 2U);
  EXPECT_EQ(std::get<Room>(joined).members.at(0).user_id, 3);
  EXPECT_EQ(member_rows(room.id), 2);
  EXPECT_EQ(member_count(room.id), 2);

  const auto transaction = connection_->begin();
  const auto state = std::get<Room>(read_room(*transaction, room.id));
  EXPECT_EQ(state.owner_user_id, 7);
  ASSERT_EQ(state.members.size(), 2U);
  EXPECT_EQ(state.members.at(0).user_id, 3);
  EXPECT_EQ(state.members.at(1).user_id, 7);
  EXPECT_TRUE(state.members.at(1).joined_at == kStart + 1ms);
  EXPECT_EQ(code_of(read_room(*transaction, room.id + 1)), "room_not_found");
}

TEST_F(RoomDatabaseTest, ListsMembersByJoinedAtThenUserId) {
  const std::int64_t id = create_id(1, 8);
  // user_id が大きいほど早く参加したことにする
  run("INSERT INTO room_members (user_id, room_id, joined_at) "
      "SELECT i, $1, $2::timestamptz - make_interval(secs => i) "
      "FROM generate_series(2, 5) AS i",
      {id, kStart});
  const auto transaction = connection_->begin();
  const auto room = std::get<Room>(read_room(*transaction, id));
  std::vector<std::int64_t> users;
  users.reserve(room.members.size());
  for (const Member& member : room.members) {
    users.push_back(member.user_id);
  }
  EXPECT_EQ(users, (std::vector<std::int64_t>{5, 4, 3, 2, 1}));
}

TEST_F(RoomDatabaseTest, RejectsWithoutChange) {
  const std::int64_t id = create_id(1, 2);
  EXPECT_EQ(code_of(join_room(id + 100, 2)), "room_not_found");
  EXPECT_EQ(code_of(join_room(id, 1)), "already_in_room");
  ASSERT_EQ(code_of(join_room(id, 2)), "");
  EXPECT_EQ(code_of(join_room(id, 3)), "room_full");
  // 参加済みの確認が、定員の確認より先
  EXPECT_EQ(code_of(join_room(id, 2)), "already_in_room");
  EXPECT_EQ(member_rows(id), 2);
  EXPECT_EQ(member_count(id), 2);

  // ルームにいる人は、別のルームを作れず、作りかけのルームも残らない
  EXPECT_EQ(code_of(create(2, 4)), "already_in_room");
  EXPECT_EQ(rooms(), 1);
  const std::int64_t other = create_id(3, 4);
  EXPECT_EQ(code_of(join_room(other, 1)), "already_in_room");
  EXPECT_EQ(member_rows(other), 1);
  EXPECT_EQ(member_count(other), 1);
}

TEST_F(RoomDatabaseTest, HoldsLockWhileWaitingAndThenReadsClock) {
  const std::int64_t id = create_id(1, 4);
  const auto other = connect();
  std::string sqlstate;
  const auto result = join_room(*connection_, id, 2, [&] {
    const auto transaction = other->begin();
    try {
      transaction->execute(
          "SELECT 1 FROM rooms WHERE id = $1 FOR UPDATE NOWAIT", {id});
    } catch (const db::Error& error) {
      sqlstate = error.sqlstate();
    }
  });
  EXPECT_EQ(code_of(result), "");
  // lock_not_available
  EXPECT_EQ(sqlstate, "55P03");
}

// 参加が 1 つの行を取り合っても、定員を超えず、人数と行数がずれないか
TEST_F(RoomDatabaseTest, FillsOnlyUpToCapacityWhenJoinedConcurrently) {
  const std::int64_t id = create_id(kUsers, 8);
  std::vector<std::string> codes(static_cast<std::size_t>(kJoiners));
  std::latch ready(kJoiners);
  {
    std::vector<std::jthread> threads;
    threads.reserve(static_cast<std::size_t>(kJoiners));
    for (std::int64_t i = 0; i < kJoiners; ++i) {
      threads.emplace_back([&, i] {
        // 待ちに入ったあとで例外が出たときは、もう一度数えない
        bool arrived = false;
        try {
          const auto connection = connect();
          ready.arrive_and_wait();
          arrived = true;
          codes.at(static_cast<std::size_t>(i)) =
              "ok:" + code_of(join_room(*connection, id, i + 1));
        } catch (const std::exception& error) {
          if (!arrived) {
            ready.count_down();
          }
          codes.at(static_cast<std::size_t>(i)) = error.what();
        }
      });
    }
  }
  std::map<std::string, int> counts;
  for (const std::string& code : codes) {
    ++counts[code];
  }
  EXPECT_EQ(counts, (std::map<std::string, int>{
                        {"ok:", 7}, {"ok:room_full", kJoiners - 7}}));
  EXPECT_EQ(member_rows(id), 8);
  EXPECT_EQ(member_count(id), 8);
}

// 1 人が、参加と作成を同時にしても、入れるルームは 1 つだけか
TEST_F(RoomDatabaseTest, EntersOnlyOneRoomWhenJoinedAndCreatedConcurrently) {
  const std::int64_t first = create_id(kUsers - 1, 8);
  const std::int64_t second = create_id(kUsers, 8);
  for (std::int64_t user_id = 1; user_id <= 6; ++user_id) {
    SCOPED_TRACE(user_id);
    std::vector<std::string> codes(3);
    std::latch ready(3);
    {
      std::vector<std::jthread> threads;
      threads.reserve(3);
      for (std::size_t i = 0; i < 3; ++i) {
        threads.emplace_back([&, i] {
          // 待ちに入ったあとで例外が出たときは、もう一度数えない
          bool arrived = false;
          try {
            const auto connection = connect();
            ready.arrive_and_wait();
            arrived = true;
            const auto transaction = connection->begin();
            auto result =
                i == 2 ? create_room(*transaction, user_id, 4, kAddress, clock_)
                       : join(*transaction, i == 0 ? first : second, user_id,
                              clock_, [] {});
            codes.at(i) = "ok:" + code_of(finish(*transaction, result));
          } catch (const std::exception& error) {
            if (!arrived) {
              ready.count_down();
            }
            codes.at(i) = error.what();
          }
        });
      }
    }
    EXPECT_EQ(std::multiset<std::string>(codes.begin(), codes.end()),
              (std::multiset<std::string>{"ok:", "ok:already_in_room",
                                          "ok:already_in_room"}));
    EXPECT_EQ(integer("SELECT count(*) FROM room_members WHERE user_id = $1",
                      {user_id}),
              1);
  }
  EXPECT_EQ(member_count(first), member_rows(first));
  EXPECT_EQ(member_count(second), member_rows(second));
  // 作れたルームは、作った人だけがいる
  EXPECT_EQ(integer("SELECT count(*) FROM rooms AS r WHERE NOT EXISTS ("
                    "SELECT 1 FROM room_members AS m WHERE m.room_id = r.id)",
                    {}),
            0);
}

TEST_F(RoomDatabaseTest, ClearsRooms) {
  const std::int64_t id = create_id(1, 4);
  ASSERT_EQ(code_of(join_room(id, 2)), "");
  ASSERT_EQ(code_of(create(3, 2)), "");
  {
    const auto transaction = connection_->begin();
    clear_rooms(*transaction);
    transaction->commit();
  }
  EXPECT_EQ(rooms(), 0);
  EXPECT_EQ(integer("SELECT count(*) FROM room_members", {}), 0);
  EXPECT_EQ(code_of(create(1, 4)), "");
}

// 処理を応答まで進める。ループのタイマーで待つ所は、待たずに続ける。
http::Response run_steps(server::Step step, db::Connection& connection) {
  while (true) {
    if (auto* response = std::get_if<http::Response>(&step.action)) {
      return std::move(*response);
    }
    if (auto* wait = std::get_if<server::Wait>(&step.action)) {
      step = wait->next();
      continue;
    }
    step = std::get<server::Offload>(step.action).work(connection)();
  }
}

TEST_F(RoomDatabaseTest, HandlesRequests) {
  sim::Random random;
  sim::Injection injection(random, {{"rooms", {}}},
                           {{std::string(kAllocatorTarget), {}},
                            {std::string(server::kDatabaseTarget), {}}});
  // user_id のトークンを付けたリクエストを、handler で応答まで進める
  const auto send = [&](const server::Handler& handler, std::int64_t user_id,
                        server::Exchange request) {
    auto exchange = std::make_shared<server::Exchange>(std::move(request));
    exchange->request.headers = {
        {"Authorization", "Bearer user-" + std::to_string(user_id)}};
    exchange->injection =
        std::make_shared<server::EndpointInjection>(injection, "rooms");
    return run_steps(handler(exchange), *connection_);
  };
  const auto create_room_handler = create_handler(clock_, random);
  const auto post_room = [&](std::int64_t user_id, std::string body) {
    server::Exchange request;
    request.request.body = std::move(body);
    return send(create_room_handler, user_id, std::move(request));
  };
  const auto to_room = [&](const server::Handler& handler, std::int64_t user_id,
                           const std::string& room_id) {
    server::Exchange request;
    request.parameters = {{"room_id", room_id}};
    return send(handler, user_id, std::move(request));
  };

  // 割り当てに失敗すると、ルームを作らない
  ASSERT_EQ(injection.change_target(kAllocatorTarget, {.fail_next = 1}),
            sim::ChangeResult::kChanged);
  const auto unavailable = post_room(1, "");
  EXPECT_EQ(unavailable.status, 503);
  EXPECT_EQ(rooms(), 0);
  EXPECT_EQ(integer("SELECT count(*) FROM room_members", {}), 0);

  const auto created = post_room(1, R"({"capacity":2})");
  ASSERT_EQ(created.status, 201) << created.body;
  const auto body = nlohmann::json::parse(created.body);
  const auto id = std::to_string(body["id"].get<std::int64_t>());
  EXPECT_EQ(body["capacity"], 2);
  EXPECT_EQ(body["owner_user_id"], 1);
  EXPECT_TRUE(body["server_address"].get<std::string>().starts_with("game-"));
  EXPECT_EQ(body["created_at"], "2026-01-01T00:00:00.001Z");

  EXPECT_EQ(post_room(1, "").status, 409);
  EXPECT_EQ(to_room(join_handler(clock_), 2, id).status, 200);
  const auto full = to_room(join_handler(clock_), 3, id);
  EXPECT_EQ(full.status, 409);
  EXPECT_EQ(nlohmann::json::parse(full.body)["error"]["code"], "room_full");

  const auto state = to_room(room_handler(clock_), 3, id);
  ASSERT_EQ(state.status, 200);
  auto expected = body;
  expected["members"].push_back({{"user_id", 2},
                                 {"name", "user-2"},
                                 {"joined_at", "2026-01-01T00:00:00.001Z"}});
  EXPECT_EQ(nlohmann::json::parse(state.body), expected);
  EXPECT_EQ(rooms(), 1);
}

}  // namespace
}  // namespace ghost::room
