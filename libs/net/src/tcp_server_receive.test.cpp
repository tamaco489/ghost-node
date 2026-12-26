#include <gtest/gtest.h>

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ghost/net/event_loop.hpp"
#include "ghost/net/tcp_server.hpp"
#include "test_tcp.hpp"

namespace ghost::net {
namespace {

TEST(TcpServerTest, KeepsPartialDataUntilHandlerUsesIt) {
  EventLoop loop;
  RecordingHandler handler;
  TcpServer server(loop, make_options(), handler);
  handler.react = [&](ConnectionId id, std::string_view data) {
    const std::size_t end = data.find('\n');
    if (end == std::string_view::npos) {
      return used(0);
    }
    EXPECT_EQ(
      server.write(id, data.substr(0, end + 1)), WriteResult::kAccepted
    );
    return used(end + 1);
  };
  const LoopThread thread(loop);
  Client client;
  ASSERT_TRUE(client.connect(server));

  ASSERT_TRUE(client.send("ab"));
  ASSERT_TRUE(handler.wait_received(1));
  ASSERT_TRUE(client.send("c\nde\nf"));
  EXPECT_EQ(client.receive_exactly(7), "abc\nde\n");

  ASSERT_TRUE(handler.wait_received(4));
  EXPECT_EQ(
    handler.received(),
    (std::vector<std::string>{"ab", "abc\nde\nf", "de\nf", "f"})
  );
}

TEST(TcpServerTest, HoldsNextDataWhileProcessing) {
  EventLoop loop;
  RecordingHandler handler;
  TcpServer server(loop, make_options(), handler);
  handler.react = [&](ConnectionId id, std::string_view) {
    server.set_processing(id, true);
    return used(1);
  };
  LoopThread thread(loop);
  Client client;
  ASSERT_TRUE(client.connect(server));
  ASSERT_TRUE(client.send("ab"));
  const std::optional<ConnectionId> id = handler.wait_received(1);
  ASSERT_TRUE(id);

  ASSERT_TRUE(client.send("c"));
  // 届いたデータの通知を処理する回を、確実に挟む
  thread.wait_turn();
  thread.run([&] {
    EXPECT_EQ(handler.received().size(), 1U);
    EXPECT_EQ(server.write(*id, "1"), WriteResult::kAccepted);
    server.set_processing(*id, false);
    // この呼び出しの中からは、on_receive を呼ばない
    EXPECT_EQ(handler.received().size(), 1U);
  });

  EXPECT_EQ(client.receive_exactly(1), "1");
  ASSERT_TRUE(handler.wait_received(2));
  EXPECT_EQ(handler.received().at(1).front(), 'b');
}

TEST(TcpServerTest, LimitsReceiveBuffer) {
  constexpr std::size_t kLimit = 1000;
  constexpr std::size_t kTotal = 5000;
  EventLoop loop;
  RecordingHandler handler;
  TcpServerOptions options = make_options();
  options.max_receive_buffer = kLimit;
  TcpServer server(loop, options, handler);
  std::string joined;
  handler.react = [&](ConnectionId id, std::string_view data) {
    EXPECT_LE(data.size(), kLimit);
    // いっぱいになるまで使わない
    if (data.size() < kLimit) {
      return used(0);
    }
    joined += data;
    if (joined.size() == kTotal) {
      EXPECT_EQ(server.write(id, "ok"), WriteResult::kAccepted);
    }
    return used(data.size());
  };
  LoopThread thread(loop);
  Client client;
  ASSERT_TRUE(client.connect(server));
  const std::string sent = make_pattern(kTotal);
  ASSERT_TRUE(client.send(sent));

  EXPECT_EQ(client.receive_exactly(2), "ok");
  thread.stop();
  EXPECT_TRUE(joined == sent);
}

TEST(TcpServerTest, IgnoresRemainingEventOfConnectionClosedInSameBatch) {
  EventLoop loop;
  RecordingHandler handler;
  TcpServer server(loop, make_options(), handler);
  std::vector<ConnectionId> ids;
  handler.react = [&](ConnectionId id, std::string_view data) {
    if (data == "hello") {
      ids.push_back(id);
      return used(data.size());
    }
    // 同じ回に通知が届いている、ほかの接続と自分を閉じる
    for (const ConnectionId other : ids) {
      server.close(other);
    }
    // 閉じたあとも、戻るまでは data を読める
    EXPECT_EQ(data, "go");
    return used(data.size());
  };
  LoopThread thread(loop);
  std::vector<Client> clients(8);
  for (Client& client : clients) {
    ASSERT_TRUE(client.connect(server));
    ASSERT_TRUE(client.send("hello"));
  }
  ASSERT_TRUE(handler.wait_received(clients.size()));

  // ループを止めている間に、すべての接続へ送り、同じ回に通知させる
  thread.run([&] {
    for (Client& client : clients) {
      EXPECT_TRUE(client.send("go"));
    }
  });
  thread.wait_turn();

  EXPECT_EQ(handler.received().size(), clients.size() + 1);
  EXPECT_EQ(server.stats().open, 0U);
  EXPECT_TRUE(handler.closed().empty());
}

TEST(TcpServerTest, DoesNotRepeatUnusedDataWithoutNewData) {
  // 1 回では書ききれず、書けるという通知でも続きを進める大きさ
  const std::string response = make_pattern(std::size_t{4} * 1024 * 1024);
  EventLoop loop;
  RecordingHandler handler;
  TcpServer server(loop, make_options(), handler);
  handler.react = [&](ConnectionId id, std::string_view data) {
    if (data == "a") {
      server.set_processing(id, true);
      EXPECT_EQ(server.write(id, response), WriteResult::kAccepted);
      server.set_processing(id, false);
    }
    return used(0);
  };
  LoopThread thread(loop);
  Client client;
  ASSERT_TRUE(client.connect(server));
  ASSERT_TRUE(client.send("a"));
  EXPECT_TRUE(client.receive_exactly(response.size()) == response);
  thread.wait_turn();
  thread.wait_turn();
  EXPECT_EQ(handler.received().size(), 1U);

  // 新しいデータが届くと、つなげて渡す
  ASSERT_TRUE(client.send("b"));
  ASSERT_TRUE(handler.wait_received(2));
  EXPECT_EQ(handler.received(), (std::vector<std::string>{"a", "ab"}));
}

TEST(TcpServerTest, RedeliversUnusedDataAfterProcessing) {
  EventLoop loop;
  RecordingHandler handler;
  TcpServer server(loop, make_options(), handler);
  handler.react = [&, first =
                        true](ConnectionId id, std::string_view data) mutable {
    if (std::exchange(first, false)) {
      server.set_processing(id, true);
      return used(0);
    }
    return used(data.size());
  };
  LoopThread thread(loop);
  Client client;
  ASSERT_TRUE(client.connect(server));
  ASSERT_TRUE(client.send("a"));
  const std::optional<ConnectionId> id = handler.wait_received(1);
  ASSERT_TRUE(id);

  thread.run([&] { server.set_processing(*id, false); });

  ASSERT_TRUE(handler.wait_received(2));
  EXPECT_EQ(handler.received(), (std::vector<std::string>{"a", "a"}));
}

TEST(TcpServerTest, DeliversPipelinedDataAfterLargeResponse) {
  const std::string response = make_pattern(kLargeSize);
  EventLoop loop;
  RecordingHandler handler;
  TcpServer server(loop, make_options(), handler);
  handler.react = [&](ConnectionId id, std::string_view data) {
    EXPECT_EQ(
      server.write(id, data.front() == '1' ? response : "second"),
      WriteResult::kAccepted
    );
    return used(1);
  };
  const LoopThread thread(loop);
  Client client(kSmallBuffer);
  ASSERT_TRUE(client.connect(server));
  ASSERT_TRUE(client.send("12"));

  EXPECT_TRUE(client.receive_exactly(response.size()) == response);
  EXPECT_EQ(client.receive_exactly(6), "second");
}

}  // namespace
}  // namespace ghost::net
