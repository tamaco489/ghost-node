#include <gtest/gtest.h>
#include <sys/ioctl.h>
#include <sys/resource.h>

#include <chrono>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ghost/net/event_loop.hpp"
#include "ghost/net/tcp_server.hpp"
#include "test_tcp.hpp"

namespace ghost::net {
namespace {

using std::chrono::milliseconds;
using std::chrono::seconds;

// 呼んだスレッドが使った CPU 時間。
std::chrono::microseconds thread_cpu_time() {
  rusage usage{};
  EXPECT_EQ(::getrusage(RUSAGE_THREAD, &usage), 0);
  return seconds{usage.ru_utime.tv_sec + usage.ru_stime.tv_sec} +
         std::chrono::microseconds{usage.ru_utime.tv_usec +
                                   usage.ru_stime.tv_usec};
}

TEST(TcpServerTest, WritesLargeResponseToSlowReader) {
  constexpr std::size_t kSize = std::size_t{12} * 1024 * 1024;
  constexpr int kSmallBuffer = 4096;
  const std::string response = make_pattern(kSize);
  EventLoop loop;
  RecordingHandler handler;
  TcpServer server(loop, make_options(), handler);
  handler.react = [&](ConnectionId id, std::string_view data) {
    // 2 回に分けても、順番どおりに届く
    const std::string_view all = response;
    EXPECT_EQ(server.write(id, all.substr(0, kSize / 2)),
              WriteResult::kAccepted);
    EXPECT_EQ(server.write(id, all.substr(kSize / 2)), WriteResult::kAccepted);
    return used(data.size());
  };
  const LoopThread thread(loop);
  Client client(kSmallBuffer);
  ASSERT_TRUE(client.connect(server));
  ASSERT_TRUE(client.send("a"));

  std::string actual;
  while (actual.size() < kSize) {
    const std::string part =
        client.receive_some(std::size_t{16} * 1024).value_or("");
    ASSERT_FALSE(part.empty());
    actual += part;
  }

  EXPECT_TRUE(actual == response);
  client.close();
  EXPECT_EQ(handler.wait_closed(), CloseReason::kCompleted);
}

TEST(TcpServerTest, RefusesWriteOverSendBufferLimit) {
  EventLoop loop;
  RecordingHandler handler;
  TcpServerOptions options = make_options();
  options.max_send_buffer = 4;
  TcpServer server(loop, options, handler);
  handler.react = [&](ConnectionId id, std::string_view data) {
    EXPECT_EQ(server.write(id, "12345"), WriteResult::kTooLarge);
    EXPECT_EQ(server.finish(id, "12345"), WriteResult::kTooLarge);
    EXPECT_EQ(server.write(id, "1234"), WriteResult::kAccepted);
    return used(data.size());
  };
  const LoopThread thread(loop);
  Client client;
  ASSERT_TRUE(client.connect(server));
  ASSERT_TRUE(client.send("a"));

  EXPECT_EQ(client.receive_exactly(4), "1234");
}

TEST(TcpServerTest, DoesNotSpinAfterLargeResponse) {
  constexpr auto kPeriod = milliseconds{200};
  const std::string response = make_pattern(std::size_t{12} * 1024 * 1024);
  EventLoop loop;
  RecordingHandler handler;
  TcpServer server(loop, make_options(), handler);
  handler.react = [&](ConnectionId id, std::string_view data) {
    EXPECT_EQ(server.write(id, response), WriteResult::kAccepted);
    return used(data.size());
  };
  LoopThread thread(loop);
  Client client;
  ASSERT_TRUE(client.connect(server));
  ASSERT_TRUE(client.send("a"));
  ASSERT_TRUE(client.receive_exactly(response.size()) == response);

  // ループのスレッドが、何もない間に使った CPU 時間
  std::chrono::microseconds before{};
  std::chrono::microseconds after{};
  thread.run([&] {
    before = thread_cpu_time();
    loop.add_timer(kPeriod, [&] {
      after = thread_cpu_time();
      loop.stop();
    });
  });
  thread.join();

  EXPECT_LT(after - before, kPeriod / 2);
}

TEST(TcpServerTest, LimitsAmountWrittenAtOnce) {
  // 上限の 2 倍。届いた分を二重に数えることがあるため
  constexpr int kLimit = 2 * 256 * 1024;
  const std::string response = make_pattern(std::size_t{12} * 1024 * 1024);
  EventLoop loop;
  RecordingHandler handler;
  TcpServer server(loop, make_options(), handler);
  Client client;
  int written = 0;
  handler.react = [&](ConnectionId id, std::string_view data) {
    const int server_fd = client.server_fd();
    EXPECT_EQ(server.write(id, response), WriteResult::kAccepted);
    int unacknowledged = 0;
    EXPECT_EQ(::ioctl(server_fd, TIOCOUTQ, &unacknowledged), 0);
    written = unacknowledged + client.readable_size();
    return used(data.size());
  };
  LoopThread thread(loop);
  ASSERT_TRUE(client.connect(server));
  ASSERT_TRUE(client.send("a"));
  // 書いた量を数え終わるまで、読まない
  ASSERT_TRUE(handler.wait_received(1));
  thread.run([] {});

  EXPECT_TRUE(client.receive_exactly(response.size()) == response);
  thread.stop();
  EXPECT_GT(written, 0);
  EXPECT_LE(written, kLimit);
}

// 書いたら処理中のままにし、書き終えた知らせで次に進む。上の層の使い方と同じ。
TEST(TcpServerSentTest, NotifiesAfterHandlerReturnsAndBeforeNextData) {
  EventLoop loop;
  RecordingHandler handler;
  TcpServer server(loop, make_options(), handler);
  // ループのスレッドだけで書く
  std::string log;
  handler.react = [&](ConnectionId id, std::string_view data) {
    log += "[";
    server.set_processing(id, true);
    // まとめて 1 回で知らせる
    EXPECT_EQ(server.write(id, data.substr(0, 1)), WriteResult::kAccepted);
    EXPECT_EQ(server.write(id, "."), WriteResult::kAccepted);
    log += "]";
    return used(1);
  };
  handler.sending = [&](ConnectionId id) {
    log += "s";
    server.set_processing(id, false);
  };
  handler.closing = [&] { log += "c"; };
  LoopThread thread(loop);
  Client client;
  ASSERT_TRUE(client.connect(server));
  ASSERT_TRUE(client.send("abc"));
  EXPECT_EQ(client.receive_exactly(6), "a.b.c.");
  client.close();
  EXPECT_EQ(handler.wait_closed(), CloseReason::kCompleted);
  thread.stop();
  EXPECT_EQ(log, "[]s[]s[]sc");
}

TEST(TcpServerSentTest, NotifiesWriteFromOutsideHandler) {
  EventLoop loop;
  RecordingHandler handler;
  TcpServer server(loop, make_options(), handler);
  handler.react = [&](ConnectionId id, std::string_view) {
    server.set_processing(id, true);
    return used(1);
  };
  bool writing = false;
  handler.sending = [&](ConnectionId id) {
    EXPECT_FALSE(writing);
    server.set_processing(id, false);
  };
  LoopThread thread(loop);
  Client client;
  ASSERT_TRUE(client.connect(server));
  ASSERT_TRUE(client.send("ab"));
  // 2 回目は、知らせの中で処理中を外したので届く
  for (const std::size_t count : {1U, 2U}) {
    SCOPED_TRACE(count);
    const auto id = handler.wait_received(count);
    ASSERT_TRUE(id);
    EXPECT_EQ(handler.sent_count(), count - 1);
    Clock::time_point before;
    Clock::time_point after;
    thread.run([&] {
      writing = true;
      before = Clock::now();
      EXPECT_EQ(server.write(*id, "x"), WriteResult::kAccepted);
      after = Clock::now();
      writing = false;
    });
    const auto sent_at = handler.wait_sent(count);
    EXPECT_GE(sent_at, before);
    EXPECT_LE(sent_at, after);
  }
  EXPECT_EQ(handler.received(), (std::vector<std::string>{"ab", "b"}));
}

TEST(TcpServerSentTest, RedeliversUnusedDataWhenProcessingEndsInNotification) {
  EventLoop loop;
  RecordingHandler handler;
  TcpServer server(loop, make_options(), handler);
  bool first = true;
  handler.react = [&](ConnectionId id, std::string_view data) {
    if (!std::exchange(first, false)) {
      return used(data.size());
    }
    server.set_processing(id, true);
    EXPECT_EQ(server.write(id, "x"), WriteResult::kAccepted);
    return used(0);
  };
  handler.sending = [&](ConnectionId id) { server.set_processing(id, false); };
  const LoopThread thread(loop);
  Client client;
  ASSERT_TRUE(client.connect(server));
  ASSERT_TRUE(client.send("a"));
  ASSERT_TRUE(handler.wait_received(2));
  EXPECT_EQ(handler.received(), (std::vector<std::string>{"a", "a"}));
}

TEST(TcpServerSentTest, NotifiesWriteFromNotification) {
  EventLoop loop;
  RecordingHandler handler;
  TcpServer server(loop, make_options(), handler);
  handler.react = [&](ConnectionId id, std::string_view data) {
    EXPECT_EQ(server.write(id, "1"), WriteResult::kAccepted);
    return used(data.size());
  };
  int count = 0;
  handler.sending = [&](ConnectionId id) {
    ++count;
    if (count == 1) {
      EXPECT_EQ(server.write(id, "2"), WriteResult::kAccepted);
      return;
    }
    if (count == 2) {
      EXPECT_EQ(server.finish(id, ""), WriteResult::kAccepted);
    }
  };
  const LoopThread thread(loop);
  Client client;
  ASSERT_TRUE(client.connect(server));
  ASSERT_TRUE(client.send("a"));
  EXPECT_EQ(client.receive_exactly(2), "12");
  EXPECT_EQ(client.wait_end(), 0);
  client.close();
  EXPECT_EQ(handler.wait_closed(), CloseReason::kCompleted);
  EXPECT_EQ(handler.sent_count(), 3U);
}

TEST(TcpServerSentTest, WaitsUntilSlowReaderTakesEverything) {
  constexpr int kSmallBuffer = 4096;
  const std::string response = make_pattern(std::size_t{12} * 1024 * 1024);
  EventLoop loop;
  RecordingHandler handler;
  TcpServer server(loop, make_options(), handler);
  handler.react = [&](ConnectionId id, std::string_view data) {
    EXPECT_EQ(
        data == "w" ? server.write(id, response) : server.finish(id, response),
        WriteResult::kAccepted);
    return used(data.size());
  };
  LoopThread thread(loop);
  std::size_t count = 0;
  for (const std::string_view request : {"w", "f"}) {
    SCOPED_TRACE(request);
    Client client(kSmallBuffer);
    ASSERT_TRUE(client.connect(server));
    ASSERT_TRUE(client.send(request));
    ASSERT_TRUE(handler.wait_received(++count));
    thread.run([] {});
    EXPECT_EQ(handler.sent_count(), count - 1);

    const auto reading = Clock::now();
    EXPECT_TRUE(client.receive_exactly(response.size()) == response);
    const auto sent_at = handler.wait_sent(count);
    EXPECT_GE(sent_at, reading);
    if (request == "f") {
      // すべて届けてから、RST ではなく FIN で終える
      EXPECT_EQ(client.wait_end(), 0);
    }
    client.close();
    EXPECT_EQ(handler.wait_closed(count), CloseReason::kCompleted);
  }
}

TEST(TcpServerSentTest, DoesNotNotifyWhenPeerDoesNotTakeResponse) {
  constexpr int kSmallBuffer = 4096;
  const std::string response = make_pattern(std::size_t{12} * 1024 * 1024);
  EventLoop loop;
  RecordingHandler handler;
  TcpServerOptions options = make_options();
  options.send_timeout = milliseconds{200};
  TcpServer server(loop, options, handler);
  handler.react = [&](ConnectionId id, std::string_view data) {
    EXPECT_EQ(server.write(id, response), WriteResult::kAccepted);
    return used(data.size());
  };
  std::vector<Leaving> leavings(kLeavings.begin(), kLeavings.end());
  // 離れずに、読まないまま、送信の期限が切れるのを待つ
  leavings.push_back({"stay", [](Client&) {}});
  {
    const LoopThread thread(loop);
    std::size_t count = 0;
    for (const auto& [name, leave] : leavings) {
      SCOPED_TRACE(name);
      Client client(kSmallBuffer);
      ASSERT_TRUE(client.connect(server));
      ASSERT_TRUE(client.send("a"));
      ++count;
      ASSERT_TRUE(handler.wait_received(count));
      leave(client);
      EXPECT_TRUE(handler.wait_closed(count));
    }
  }
  EXPECT_EQ(handler.sent_count(), 0U);
}

TEST(TcpServerSentTest, DoesNotNotifyWhenServerClosesAfterWriting) {
  EventLoop loop;
  RecordingHandler handler;
  TcpServer server(loop, make_options(), handler);
  handler.react = [&](ConnectionId id, std::string_view data) {
    EXPECT_EQ(server.write(id, "x"), WriteResult::kAccepted);
    server.close(id);
    return used(data.size());
  };
  {
    const LoopThread thread(loop);
    Client client;
    ASSERT_TRUE(client.connect(server));
    ASSERT_TRUE(client.send("a"));
    EXPECT_EQ(client.receive_exactly(1), "x");
    EXPECT_EQ(client.wait_end(), 0);
  }
  EXPECT_EQ(handler.sent_count(), 0U);
}

TEST(TcpServerSentTest, NotifiesFinishedWriteBeforeHandlingLaterFin) {
  EventLoop loop;
  RecordingHandler handler;
  TcpServer server(loop, make_options(), handler);
  handler.react = [&](ConnectionId id, std::string_view data) {
    server.set_processing(id, true);
    return used(data.size());
  };
  handler.sending = [&](ConnectionId id) { server.set_processing(id, false); };
  LoopThread thread(loop);
  std::size_t count = 0;
  // 次のデータと一緒に FIN が届く場合と、FIN だけの場合
  for (const std::string_view next : {"b", ""}) {
    SCOPED_TRACE(next);
    Client client;
    ASSERT_TRUE(client.connect(server));
    // 前の接続は閉じているので、送るまで増えない
    const auto received = handler.received().size();
    ASSERT_TRUE(client.send("a"));
    const auto id = handler.wait_received(received + 1);
    ASSERT_TRUE(id);
    // タイマーの中で書くと、知らせる前に、次の回の通知を先に処理する。
    // その通知に、書いたあとの切断が届くようにする
    bool fin_arrived = false;
    thread.run([&] {
      loop.add_timer(Clock::duration::zero(), [&] {
        EXPECT_EQ(server.write(*id, "x"), WriteResult::kAccepted);
        EXPECT_TRUE(client.send(next));
        client.shutdown_write();
        fin_arrived = client.wait_fin_acknowledged();
      });
    });
    ++count;
    const auto reason = handler.wait_closed(count);
    EXPECT_TRUE(fin_arrived);
    EXPECT_EQ(reason, next.empty() ? CloseReason::kCompleted
                                   : CloseReason::kDisconnected);
    EXPECT_EQ(handler.sent_count(), count);
  }
}

}  // namespace
}  // namespace ghost::net
