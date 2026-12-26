#include "ghost/http/json_body.hpp"

#include <algorithm>
#include <format>
#include <utility>

namespace ghost::http {
namespace {

// エラーの文章に入れる、本文の項目の名前の長さの上限
constexpr std::size_t kMaxQuotedName = 64;

std::string quote(std::string_view name) {
  if (name.size() <= kMaxQuotedName) {
    return std::format("\"{}\"", name);
  }
  // 文字の途中で切れても、json_response が U+FFFD に置き換える
  return std::format("\"{}...\"", name.substr(0, kMaxQuotedName));
}

// 値を作らずに本文を読み、受けられない理由を調べる。
// false を返すと、そこで読むのをやめる。
// 解析は再帰しないので、入れ子が深くてもスタックを使わない。
// DOC: https://json.nlohmann.me/features/parsing/sax_interface/
class Checker : public nlohmann::json_sax<nlohmann::json> {
 public:
  bool null() override { return count_value(); }
  bool boolean(bool /*value*/) override { return count_value(); }
  bool number_integer(number_integer_t /*value*/) override {
    return count_value();
  }
  bool number_unsigned(number_unsigned_t /*value*/) override {
    return count_value();
  }
  bool number_float(number_float_t /*value*/,
                    const string_t& /*text*/) override {
    return count_value();
  }
  bool string(string_t& /*value*/) override { return count_value(); }
  bool binary(binary_t& /*value*/) override { return count_value(); }

  bool start_object(std::size_t /*size*/) override { return open(); }
  bool end_object() override { return close(); }
  bool start_array(std::size_t /*size*/) override { return open(); }
  bool end_array() override { return close(); }

  bool key(string_t& name) override {
    return names_.back().insert(name).second ||
           fail("duplicate field " + quote(name) + " in request body");
  }

  bool parse_error(std::size_t /*position*/, const std::string& /*token*/,
                   const nlohmann::json::exception& /*error*/) override {
    // 例外の文章には本文の一部が入るので、使わない
    return fail("request body is not valid JSON");
  }

  [[nodiscard]] const std::string& message() const { return message_; }

 private:
  bool count_value() {
    return ++values_ <= kMaxJsonValues ||
           fail("request body has too many values");
  }

  bool open() {
    if (names_.size() == kMaxJsonDepth) {
      return fail("request body is nested too deeply");
    }
    names_.emplace_back();
    return count_value();
  }

  bool close() {
    names_.pop_back();
    return true;
  }

  bool fail(std::string message) {
    message_ = std::move(message);
    return false;
  }

  std::size_t values_ = 0;
  // 開いている配列とオブジェクトごとの、出てきた名前。配列では空のまま
  std::vector<std::set<std::string>> names_;
  std::string message_;
};

}  // namespace

JsonBody::JsonBody(std::string_view text) {
  // NUL は JSON に書けないが、解析器は終わりとみなし、続きを見ずに成功する
  if (text.find('\0') != std::string_view::npos) {
    fail("request body is not valid JSON");
    return;
  }
  Checker checker;
  if (!nlohmann::json::sax_parse(text, &checker)) {
    fail(checker.message());
    return;
  }
  auto value = nlohmann::json::parse(text);
  if (!value.is_object()) {
    fail("request body must be a JSON object");
    return;
  }
  object_ = std::move(value);
}

bool JsonBody::contains(std::string_view name) const {
  return object_.contains(name);
}

std::int64_t JsonBody::required_integer(std::string_view name, std::int64_t min,
                                        std::int64_t max) {
  const auto value = optional_integer(name, min, max);
  if (!value) {
    // 値が誤っていたときは、先に覚えた誤りが残る
    fail(std::format("{} is required", name));
  }
  return value.value_or(min);
}

std::optional<std::int64_t> JsonBody::optional_integer(std::string_view name,
                                                       std::int64_t min,
                                                       std::int64_t max) {
  const auto* value = find(name);
  if (value == nullptr) {
    return std::nullopt;
  }
  // 符号なしで持つのは 0 以上の整数だけ。
  // int64 を超える値は、get で負に変わる前に断る。
  // uint64 も超える値は、小数になっている
  // DOC: https://json.nlohmann.me/features/types/number_handling/
  const bool fits = value->is_number_integer() &&
                    (!value->is_number_unsigned() ||
                     std::in_range<std::int64_t>(value->get<std::uint64_t>()));
  if (fits) {
    const auto number = value->get<std::int64_t>();
    if (number >= min && number <= max) {
      return number;
    }
  }
  fail(std::format("{} must be an integer from {} to {}", name, min, max));
  return std::nullopt;
}

std::optional<std::int64_t> JsonBody::required_nullable_integer(
    std::string_view name, std::int64_t min, std::int64_t max) {
  const auto* value = find(name);
  if (value != nullptr && value->is_null()) {
    return std::nullopt;
  }
  return required_integer(name, min, max);
}

std::optional<double> JsonBody::optional_number(std::string_view name,
                                                double min, double max) {
  const auto* value = find(name);
  if (value == nullptr) {
    return std::nullopt;
  }
  if (value->is_number()) {
    const auto number = value->get<double>();
    if (number >= min && number <= max) {
      return number;
    }
  }
  fail(std::format("{} must be a number from {} to {}", name, min, max));
  return std::nullopt;
}

std::string JsonBody::required_string(std::string_view name) {
  auto value = optional_string(name);
  if (!value) {
    // 値が誤っていたときは、先に覚えた誤りが残る
    fail(std::format("{} is required", name));
    return {};
  }
  return *std::move(value);
}

std::optional<std::string> JsonBody::optional_string(std::string_view name) {
  const auto* value = find(name);
  if (value == nullptr) {
    return std::nullopt;
  }
  if (!value->is_string()) {
    fail(std::format("{} must be a string", name));
    return std::nullopt;
  }
  return value->get<std::string>();
}

std::optional<std::string> JsonBody::optional_nullable_string(
    std::string_view name) {
  const auto* value = find(name);
  if (value != nullptr && value->is_null()) {
    return std::nullopt;
  }
  return optional_string(name);
}

std::optional<std::vector<std::string>> JsonBody::optional_strings(
    std::string_view name) {
  const auto* value = find(name);
  if (value == nullptr) {
    return std::nullopt;
  }
  if (!value->is_array() ||
      !std::ranges::all_of(*value, [](const nlohmann::json& element) {
        return element.is_string();
      })) {
    fail(std::format("{} must be an array of strings", name));
    return std::nullopt;
  }
  return value->get<std::vector<std::string>>();
}

std::optional<bool> JsonBody::optional_boolean(std::string_view name) {
  const auto* value = find(name);
  if (value == nullptr) {
    return std::nullopt;
  }
  if (!value->is_boolean()) {
    fail(std::format("{} must be true or false", name));
    return std::nullopt;
  }
  return value->get<bool>();
}

void JsonBody::optional_object(std::string_view name,
                               UnknownFields unknown_fields,
                               const std::function<void(JsonBody&)>& read) {
  if (const auto* value = find(name)) {
    read_object(std::string(name), *value, unknown_fields, read);
  }
}

void JsonBody::required_object(std::string_view name,
                               UnknownFields unknown_fields,
                               const std::function<void(JsonBody&)>& read) {
  if (find(name) == nullptr) {
    fail(std::format("{} is required", name));
    return;
  }
  optional_object(name, unknown_fields, read);
}

bool JsonBody::optional_nullable_object(
    std::string_view name, UnknownFields unknown_fields,
    const std::function<void(JsonBody&)>& read) {
  const auto* value = find(name);
  if (value == nullptr) {
    return false;
  }
  if (!value->is_null()) {
    read_object(std::string(name), *value, unknown_fields, read);
  }
  return true;
}

bool JsonBody::optional_objects(std::string_view name,
                                UnknownFields unknown_fields,
                                const std::function<void(JsonBody&)>& read) {
  const auto* value = find(name);
  if (value == nullptr) {
    return false;
  }
  if (!value->is_array()) {
    fail(std::format("{} must be an array of objects", name));
    return true;
  }
  for (std::size_t i = 0; i < value->size(); ++i) {
    read_object(std::format("{}[{}]", name, i), value->at(i), unknown_fields,
                read);
  }
  return true;
}

void JsonBody::read_object(const std::string& label,
                           const nlohmann::json& value,
                           UnknownFields unknown_fields,
                           const std::function<void(JsonBody&)>& read) {
  if (!value.is_object()) {
    fail(std::format("{} must be an object", label));
    return;
  }
  // 重なった項目、深さ、値の数は、外側を読むときに、中まで調べてある
  JsonBody fields;
  fields.object_ = value;
  read(fields);
  if (const auto error = fields.finish(unknown_fields)) {
    fail(std::format("{}: {}", label, error->message));
  }
}

std::optional<Error> JsonBody::finish(UnknownFields unknown_fields) const {
  if (error_ || unknown_fields == UnknownFields::kIgnore) {
    return error_;
  }
  for (const auto& [name, value] : object_.items()) {
    if (!known_names_.contains(name)) {
      return invalid_parameter("unexpected field " + quote(name) +
                               " in request body");
    }
  }
  return std::nullopt;
}

const nlohmann::json* JsonBody::find(std::string_view name) {
  known_names_.emplace(name);
  const auto found = object_.find(name);
  return found == object_.end() ? nullptr : &*found;
}

void JsonBody::fail(std::string message) {
  if (!error_) {
    error_ = invalid_parameter(std::move(message));
  }
}

}  // namespace ghost::http
