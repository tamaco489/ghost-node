#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include "ghost/net/event_loop.hpp"

namespace ghost::net {

// 接続の番号。同じ EventLoop の中では、閉じたあとも使い回さない。
enum class ConnectionId : std::uint64_t {};

// 送信側を閉じたあと、相手が閉じるのを待つ時間の既定値。
inline constexpr std::chrono::steady_clock::duration kDefaultDrainTimeout =
    std::chrono::seconds{1};

// 1 つのポートの設定。上限と期限には、必ず 0 より大きい値を入れる。
struct TcpServerOptions {
  // IPv4 のアドレス。名前は使えない
  std::string address = "127.0.0.1";
  // 0 なら OS が選ぶ
  std::uint16_t port = 0;

  std::size_t max_connections = 0;
  // 上の層がまだ使っていない、受信したバイト数の上限
  std::size_t max_receive_buffer = 0;
  // まだ送れていないバイト数の上限
  std::size_t max_send_buffer = 0;

  // 次のデータの 1 バイト目を待つ時間
  std::chrono::steady_clock::duration idle_timeout{};
  // データの 1 バイト目が届いてから、上の層が最後まで使うまでの合計の時間
  std::chrono::steady_clock::duration receive_timeout{};
  // 書ききれなかった分を、最後まで書くまでの合計の時間
  std::chrono::steady_clock::duration send_timeout{};
  // finish で送信側を閉じてから、相手が閉じるまでの合計の時間
  std::chrono::steady_clock::duration drain_timeout = kDefaultDrainTimeout;
};

struct TcpServerStats {
  // 今開いている接続の数
  std::uint64_t open = 0;
  // 受け付けた累計。上限で閉じた分は含まない
  std::uint64_t accepted = 0;
  // 上限を超えたので、受けてすぐ閉じた累計
  std::uint64_t rejected = 0;
  // fd やメモリーが足りず、受け付けを一時的に止めた累計
  std::uint64_t accept_paused = 0;
};

enum class CloseReason : std::uint8_t {
  // 応答を書き終えたあとに相手が閉じた。または、finish の閉じ方が終わった
  kCompleted,
  // 応答を書き終える前か、データの途中で、相手が切った
  kDisconnected,
  kIdleTimeout,
  kReceiveTimeout,
  kSendTimeout,
  // begin_shutdown のあとに、アイドルになった
  kShutdown,
};

// on_receive の結果。
struct ReceiveResult {
  // data の先頭から使ったバイト数。使わなかった分は貯めておく
  std::size_t used = 0;
  // まだデータの途中か。
  // true の間は、使わなかった分がなくても、続きを待っているものとする。
  // アイドルではなく、受信の期限をかける
  bool partial = false;
};

enum class WriteResult : std::uint8_t {
  // 引き受けた。送れなかったときは on_close で知らせる
  kAccepted,
  // その番号の接続はもう書けない。データは捨てた
  kNotOpen,
  // 送信バッファーの上限を超える。1 バイトも送っていない
  kTooLarge,
};

// 上の層が実装する。どれも、ループのスレッドで呼ばれる。
// 中から TcpServer の関数を呼んでよい。TcpServer を壊してはいけない。
class ConnectionHandler {
 public:
  ConnectionHandler() = default;
  virtual ~ConnectionHandler() = default;

  ConnectionHandler(const ConnectionHandler&) = delete;
  ConnectionHandler& operator=(const ConnectionHandler&) = delete;
  ConnectionHandler(ConnectionHandler&&) = delete;
  ConnectionHandler& operator=(ConnectionHandler&&) = delete;

  // まだ使っていないデータを、先頭からすべて渡す。
  // 1 バイト以上使って残りがあれば、続けてもう一度呼ばれる。
  // 1 バイトも使わなければ、新しいデータが届くまで呼ばれない。
  // この中で set_processing を true から false に戻しても同じ。
  // data は、戻るまでの間だけ使える。
  virtual ReceiveResult on_receive(ConnectionId id, std::string_view data) = 0;

  // write か finish が引き受けた分を、すべてソケットに書き終え、
  // 送信待ちがなくなったあとに呼ばれる。
  // sent_at は、最後のバイトを書いた時刻。
  //
  // - TcpServer の関数の中から呼ばれることはない。
  //   on_receive の中で書いたときは、on_receive から戻ったあとに呼ばれる
  // - 呼ばれる前に何度か書くと、まとめて 1 回になる
  // - 書き終えた分の知らせは、
  //   その接続の次の on_receive と on_close より先に届く。
  //   on_sent の中で書いた分だけは、この順番を約束しない
  // - finish のときも同じ。相手が閉じるのは待たない。
  //   送信側を閉じる前に呼ばれることも、閉じたあとに呼ばれることもある
  // - 書き終える前に接続が閉じるときは、呼ばれず、on_close だけが呼ばれる。
  //   書き終える前に相手の FIN を受けていたときも同じ。
  //   close で閉じたときは、どちらも呼ばれない
  virtual void on_sent(ConnectionId id,
                       std::chrono::steady_clock::time_point sent_at) = 0;

  // 接続が閉じたあとに、1 回だけ呼ばれる。close で閉じた接続では呼ばれない。
  // TcpServer の関数の中から呼ばれることはない。
  virtual void on_close(ConnectionId id, CloseReason reason) = 0;
};

// 1 つのポートで受け付け、接続の読み書きと期限を扱う。
//
// 同じ EventLoop に、複数を載せられる。
// stats のほかは、ループのスレッドか、ループが動いていないときにだけ呼ぶ。
// 作るときと壊すときも同じ。
// loop と handler は、これより長く生きている必要がある。
class TcpServer {
 public:
  // 待ち受けを始める。
  // 設定の誤りは std::invalid_argument を投げる。
  // 待ち受けの失敗は std::system_error を投げる。
  TcpServer(EventLoop& loop, const TcpServerOptions& options,
            ConnectionHandler& handler);
  // 残っている接続を、知らせずに閉じる。
  ~TcpServer();

  TcpServer(const TcpServer&) = delete;
  TcpServer& operator=(const TcpServer&) = delete;
  TcpServer(TcpServer&&) = delete;
  TcpServer& operator=(TcpServer&&) = delete;

  // 待ち受けているポート。
  [[nodiscard]] std::uint16_t port() const;

  // どのスレッドからも読める。
  [[nodiscard]] TcpServerStats stats() const;

  // 処理中かどうかを変える。処理中は、期限を適用せず、on_receive を呼ばない。
  // 応答は write で書き、そのあとで false に戻す。
  // 書き終えてから次のデータを受けたいときは、on_sent の中で戻す。
  // on_receive の外で戻すと、残っているデータを on_receive に渡す。
  // 渡すデータには、前に渡した分も含む。
  void set_processing(ConnectionId id, bool processing);

  // データを書く。書ききれない分は覚えておき、書けるようになってから続ける。
  [[nodiscard]] WriteResult write(ConnectionId id, std::string_view data);

  // データを書き終えたら送信側を閉じ、残りを読み捨ててから閉じる。
  // 処理中の印は消える。kTooLarge のときは、何も変えない。
  [[nodiscard]] WriteResult finish(ConnectionId id, std::string_view data);

  // 何も書かずに、すぐ閉じる。書ききれていない分も捨てる。
  void close(ConnectionId id);

  // 受け付けを止め、アイドルの接続を閉じる。
  // 処理中、送受信中、データの途中の接続は、アイドルになったときに閉じる。
  // すべて閉じると、stats().open が 0 になる。
  void begin_shutdown();

 private:
  class Impl;

  std::unique_ptr<Impl> impl_;
};

}  // namespace ghost::net
