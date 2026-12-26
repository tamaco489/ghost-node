#pragma once

#include <chrono>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace ghost::db {

// timestamptz の値。PostgreSQL と同じマイクロ秒まで持つ。
using Timestamp = std::chrono::sys_time<std::chrono::microseconds>;

// 扱う型。順に int、bigint、text、timestamptz に対応する。
template <typename T>
concept ValueType =
    std::same_as<T, std::int32_t> || std::same_as<T, std::int64_t> ||
    std::same_as<T, std::string> || std::same_as<T, Timestamp>;

// SQL の引数と、結果の 1 つの列。NULL も、どの型の NULL かを持つ。
//
// 引数の型は、渡した C++ の型だけで決まる。
// ほかの型の列と比べるときと、列に入れるときの変換は、
// PostgreSQL の決まりに従う。
class Value {
 public:
  // SQL の引数にそのまま書けるように、explicit にしない。
  // bool や unsigned などは、黙って変換せずにコンパイルの誤りにする
  template <ValueType T>
  Value(T value) : data_(std::optional<T>(std::move(value))) {}

  // 値がなければ NULL
  template <ValueType T>
  Value(std::optional<T> value) : data_(std::move(value)) {}

  Value(std::string_view value) : Value(std::string(value)) {}
  Value(const char* value) : Value(std::string(value)) {}
  Value(std::nullptr_t) = delete;

  // 秒やミリ秒の時刻。マイクロ秒より細かいものは、呼ぶ側で丸める
  template <typename Duration>
    requires(!std::same_as<Duration, std::chrono::microseconds> &&
             std::convertible_to<Duration, std::chrono::microseconds>)
  Value(std::chrono::sys_time<Duration> value) : Value(Timestamp(value)) {}

  [[nodiscard]] bool is_null() const {
    return std::visit([](const auto& value) { return !value.has_value(); },
                      data_);
  }

  // 値を返す。型が違うか、NULL なら ValueError を投げる。
  // int の列を std::int64_t で読むような、広げる変換もしない。
  template <ValueType T>
  [[nodiscard]] T get() const {
    std::optional<T> value = get_optional<T>();
    if (!value) {
      throw_null();
    }
    return *std::move(value);
  }

  // NULL なら std::nullopt を返す。型が違えば、NULL でも ValueError を投げる。
  template <ValueType T>
  [[nodiscard]] std::optional<T> get_optional() const {
    const auto* value = std::get_if<std::optional<T>>(&data_);
    if (value == nullptr) {
      throw_type_mismatch();
    }
    return *value;
  }

  using Data =
      std::variant<std::optional<std::int32_t>, std::optional<std::int64_t>,
                   std::optional<std::string>, std::optional<Timestamp>>;
  [[nodiscard]] const Data& data() const { return data_; }

 private:
  [[noreturn]] static void throw_null();
  [[noreturn]] static void throw_type_mismatch();

  Data data_;
};

// 列は、SELECT や RETURNING に書いた順に並ぶ。at() で読む。
using Row = std::vector<Value>;

struct Result {
  std::vector<Row> rows;
  // INSERT、UPDATE、DELETE などでは影響した行数、SELECT では読んだ行数
  std::int64_t affected_rows = 0;
};

}  // namespace ghost::db
