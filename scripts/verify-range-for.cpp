// .clang-query の条件を確かめるためのコード。scripts/verify-range-for.sh だけが解析し、ビルドと tidy には入れない。
// 「// NG」の行だけが見つかり、「// OK」の行は見つからないことを確かめる
#include <span>
#include <string_view>
#include <vector>

struct iteration_proxy {
  const int* begin() const;
  const int* end() const;
};

// nlohmann/json の値をまねる。一時オブジェクトに後始末がある型にする
struct Json {
  ~Json();
  const Json& at(int key) const;
  const Json& operator[](int key) const;
  iteration_proxy items() const;
  const Json* begin() const;
  const Json* end() const;
};

struct Holder {
  ~Holder();
  const std::vector<int>& values() const;
  std::vector<int> copy() const;
  std::string_view text() const;
  std::span<const int> numbers() const;
  std::vector<int> data;
};

Json make_json();
const Json& global_json();
Holder make_holder();

void bad() {
  for (const auto& x : make_json().at(0)) {}              // NG
  for (const auto& x : make_json()[0]) {}                 // NG
  for (const auto& x : make_json().items()) {}            // NG
  for (const auto& x : make_json().at(0).at(1)) {}        // NG
  for (const auto& x : make_json().at(0).at(1).at(2)) {}  // NG
  for (const auto& x : make_json().at(0)[1]) {}           // NG
  for (const auto& x : make_holder().values()) {}         // NG
  for (const auto& x : make_holder().text()) {}           // NG
  for (const auto& x : make_holder().numbers()) {}        // NG
}

void good() {
  const auto json = make_json();
  const auto holder = make_holder();
  for (const auto& x : json.at(0)) {}           // OK
  for (const auto& x : json[0]) {}              // OK
  for (const auto& x : json.items()) {}         // OK
  for (const auto& x : make_json()) {}          // OK
  for (const auto& x : make_holder().copy()) {} // OK
  for (const auto& x : make_holder().data) {}   // OK
  for (const auto& x : holder.values()) {}      // OK
  for (const auto& x : global_json().at(0)) {}  // OK
  for (const auto& x : global_json()[0]) {}     // OK
}
