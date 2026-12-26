#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <nlohmann/json.hpp>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "ghost/http/error.hpp"

namespace ghost::http {

// 本文の JSON の、入れ子の深さと値の数の上限。
// 1 MiB の本文を `[` や `0,` で埋めると、
// 読んだあとの大きさが本文の何十倍にもなり、ループのスレッドも長く止まる。
// そのため、値を作る前に数えて断る。
// 配列とオブジェクトも 1 つと数える
inline constexpr std::size_t kMaxJsonDepth = 16;
inline constexpr std::size_t kMaxJsonValues = 10'000;

// 読まなかった項目が本文にあるときの扱い。
enum class UnknownFields : std::uint8_t { kReject, kIgnore };

// リクエストの本文の JSON のオブジェクトから、項目を 1 つずつ読む。
//
// 誤りは、見つけた最初の 1 つを覚える。
// finish() が、それを 400 の invalid_parameter にして返す。
// 誤りのあった項目の値は、代わりの値になる。
// 必ず、読んだ値を使う前に finish() を呼ぶ。
//
//   http::JsonBody body(exchange->request.body);
//   const auto count = body.required_integer("count", 1, 99);
//   if (const auto error = body.finish(http::UnknownFields::kIgnore)) {
//     return http::error_response(*error);
//   }
//   use(count);
class JsonBody {
 public:
  // 次のものは誤りにする。
  // - JSON のオブジェクトでない
  // - 同じ名前の項目が 2 つある。入れ子の中と、読まない項目も調べる
  // - kMaxJsonDepth か kMaxJsonValues を超える
  explicit JsonBody(std::string_view text);

  // 項目が本文にあるか。null でも true を返す。
  // 読んだことにはしないので、知らない項目にしないためには、
  // ほかの関数でも読む。
  [[nodiscard]] bool contains(std::string_view name) const;

  // 整数の項目。JSON の整数だけを受け、`1.0`、`1e3`、`"1"` は誤りにする。
  // なければ誤りにする。誤りのときは min を返す。
  [[nodiscard]] std::int64_t required_integer(std::string_view name,
                                              std::int64_t min,
                                              std::int64_t max);
  // なければ nullopt を返す。null は、ないものとせず、誤りにする。
  [[nodiscard]] std::optional<std::int64_t> optional_integer(
      std::string_view name, std::int64_t min, std::int64_t max);

  // null も書ける整数の項目。null なら nullopt を返す。なければ誤りにする。
  [[nodiscard]] std::optional<std::int64_t> required_nullable_integer(
      std::string_view name, std::int64_t min, std::int64_t max);

  // 小数も整数も受ける項目。なければ nullopt を返す。null は誤りにする。
  [[nodiscard]] std::optional<double> optional_number(std::string_view name,
                                                      double min, double max);

  // 文字列の項目。なければ誤りにする。誤りのときは空の文字列を返す。
  [[nodiscard]] std::string required_string(std::string_view name);

  // なければ nullopt を返す。null は誤りにする。
  [[nodiscard]] std::optional<std::string> optional_string(
      std::string_view name);

  // null も書ける文字列の項目。ないか null なら、nullopt を返す。
  // この 2 つを分けるときは、contains() も使う。
  [[nodiscard]] std::optional<std::string> optional_nullable_string(
      std::string_view name);

  // 文字列だけの配列の項目。空の配列も受ける。なければ nullopt を返す。
  // null と、文字列でない要素は誤りにする。
  [[nodiscard]] std::optional<std::vector<std::string>> optional_strings(
      std::string_view name);

  // true か false の項目。なければ nullopt を返す。null は誤りにする。
  [[nodiscard]] std::optional<bool> optional_boolean(std::string_view name);

  // オブジェクトの項目。あれば read に渡し、中の項目を読ませる。
  // なければ、read を呼ばない。
  // null と、オブジェクトでない値は誤りにし、read を呼ばない。
  //
  // 中の項目の誤りは、この本文の誤りとして覚える。
  // unknown_fields が kReject のときの、read が読まなかった項目も同じ。
  // read の中で finish() を呼ばなくてよい。
  //
  //   body.optional_object("range", http::UnknownFields::kReject,
  //                        [&min](http::JsonBody& range) {
  //                          min = range.optional_integer("min", 0, 9);
  //                        });
  void optional_object(std::string_view name, UnknownFields unknown_fields,
                       const std::function<void(JsonBody&)>& read);

  // なければ誤りにし、read を呼ばない。ほかは optional_object と同じ。
  void required_object(std::string_view name, UnknownFields unknown_fields,
                       const std::function<void(JsonBody&)>& read);

  // null も書けるオブジェクトの項目。null なら、read を呼ばない。
  // なければ false を返す。あれば、null でも true を返す。
  // ほかは optional_object と同じ。
  bool optional_nullable_object(std::string_view name,
                                UnknownFields unknown_fields,
                                const std::function<void(JsonBody&)>& read);

  // オブジェクトの配列の項目。要素ごとに、先頭から順に read に渡す。
  // なければ、read を呼ばずに false を返す。あれば、空の配列でも true を返す。
  // null と、配列でない値と、オブジェクトでない要素は誤りにする。
  // 中の項目の誤りの扱いは optional_object と同じ。
  bool optional_objects(std::string_view name, UnknownFields unknown_fields,
                        const std::function<void(JsonBody&)>& read);

  // すべて正しければ nullopt を返す。
  // required_* と optional_* で 1 度も読んでいない項目を、
  // 知らない項目とみなす。
  [[nodiscard]] std::optional<Error> finish(UnknownFields unknown_fields) const;

 private:
  // 空のオブジェクト
  JsonBody() = default;

  // 中の項目を read に読ませ、誤りを label を付けて覚える
  void read_object(const std::string& label, const nlohmann::json& value,
                   UnknownFields unknown_fields,
                   const std::function<void(JsonBody&)>& read);
  // なければ nullptr
  const nlohmann::json* find(std::string_view name);
  void fail(std::string message);

  // 本文に誤りがあれば、空のオブジェクト
  nlohmann::json object_ = nlohmann::json::object();
  std::set<std::string, std::less<>> known_names_;
  std::optional<Error> error_;
};

}  // namespace ghost::http
