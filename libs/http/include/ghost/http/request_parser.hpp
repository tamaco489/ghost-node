#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "ghost/http/header.hpp"

namespace ghost::http {

// リクエスト行の先頭から、ヘッダーの終わりの空行までの上限。改行も数える
inline constexpr std::size_t kMaxHeadSize = std::size_t{16} * 1024;
// 本文の上限
inline constexpr std::size_t kMaxBodySize = std::size_t{1024} * 1024;

// 取り出したリクエスト。文字列はすべてコピーで、解析器の状態によらず使える。
struct Request {
  std::string method;
  // `%` は復号しない。OPTIONS のときだけ `*` になることがある
  std::string path;
  // 最初の `?` より後ろ。`?` がなければ空
  std::string query;
  // 届いた順。名前は届いたとおりの大文字と小文字で持つ
  std::vector<Header> headers;
  std::string body;
  // false なら、応答に Connection: close を付け、書き終えたら接続を閉じる
  bool keep_alive = true;

  // 名前が合う最初のヘッダーの値。大文字と小文字は区別しない。なければ nullptr
  [[nodiscard]] const std::string* find_header(std::string_view name) const;
};

// 続きのバイト列が要る。
struct NeedMore {};

// クライアントが、本文を送る前に 100 Continue を待っている。
// 受けるなら kContinueResponse を送り、残りを渡して parse() をもう一度呼ぶ。
// 断るなら最終の応答に Connection: close を付け、接続を閉じる。
// 本文が続けて届くかが分からず、次のリクエストの始まりを決められないため。
struct ExpectContinue {
  // 本文が空のリクエスト
  Request head;
};

// 解析のエラー。応答に Connection: close を付け、必ず接続を閉じる。
struct ParseError {
  int status;
  std::string code;
};

using ParseResult = std::variant<NeedMore, ExpectContinue, Request, ParseError>;

struct ParseOutput {
  // 渡されたバイト列のうち、先頭から使った長さ。残りは、次に渡し直す
  std::size_t consumed;
  ParseResult result;
};

// 1 つの接続のバイト列から、リクエストを 1 件ずつ取り出す。
// 持つのは、読みかけの行と、読んでいるリクエストの中身だけ。
class RequestParser {
 public:
  // まだ使っていないバイト列を渡し、次の結果を受け取る。空でもよい。
  //
  // - NeedMore: すべて使った。続きが届いたら、続きだけを渡す
  // - ExpectContinue: ヘッダーの終わりまで使った
  // - Request: そのリクエストの終わりまで使った
  // - ParseError: すべて使ったことにして捨てた
  //
  // Request の応答を書き終えたら、新しい受信を待たずに残りを渡す。
  // 次のリクエストが、もう届いていることがあるため。
  //
  // エラーのあとは、渡された分を捨てて、同じエラーを返し続ける。keep_alive が
  // false のリクエストのあとは、渡された分を捨てて、NeedMore を返し続ける。
  //
  // メモリーの不足などで例外を投げたあとは、区切りが分からない。この解析器を
  // 使わず、接続を閉じる。
  [[nodiscard]] ParseOutput parse(std::string_view bytes);

  // リクエストの途中か。1 バイト以上使ってから、Request を返すまで true。
  // 読み飛ばす空行だけを使ったときも true。エラーのあとは false。
  // まだ渡していない残りは含まない。
  [[nodiscard]] bool in_progress() const;

 private:
  enum class State : std::uint8_t {
    kRequestLine,
    kHeaders,
    kBody,
    kClosed,
    kFailed
  };

  // 使った分を bytes の先頭から除きながら、ヘッダーを 1 行ずつ読む。
  // 続きが要るときは false を返す。
  bool read_head(std::string_view& bytes);
  // 上限までに空行がないときの失敗。原因がリクエスト行なら 414、ほかは 431。
  void fail_too_large_head();
  // 改行まで含む 1 行を読む。line は partial_line_ を指すことがある。
  void parse_line(std::string_view line);
  void parse_request_line(std::string_view line);
  void parse_header_line(std::string_view line);
  void finish_head();
  void fail(int status, std::string_view code);

  State state_ = State::kRequestLine;
  // 改行がまだ届いていない行
  std::string partial_line_;
  // 読み終えた行の長さの合計と、そのうちのリクエスト行の長さ
  std::size_t head_size_ = 0;
  std::size_t request_line_size_ = 0;
  bool skipped_empty_line_ = false;

  Request request_;
  std::size_t content_length_ = 0;
  bool expects_continue_ = false;
  std::optional<ParseError> error_;
};

}  // namespace ghost::http
