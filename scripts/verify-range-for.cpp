// .clang-tidy の custom-range-for-lifetime を確かめるためのコード。
// scripts/verify-range-for.sh だけが解析し、ビルドと tidy には入れない。
// 「// NG」の行だけが見つかり、「// OK」の行は見つからないことを確かめる
#include <span>
#include <string>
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

// デストラクターのない型。一時オブジェクトに後始末の式が付かない
struct Plain {
  const std::vector<int>& operator[](int key) const;
};

// const ではないメンバー関数は、一時オブジェクトを型の変換なしで受け取る
struct Mutable {
  ~Mutable();
  std::vector<int>& at(int key);
  std::vector<int>& operator[](int key);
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
Plain make_plain();
Mutable make_mutable();

void bad() {
  for (const Json& x : make_json().at(0)) {}              // NG
  for (const Json& x : make_json()[0]) {}                 // NG
  for (const int& x : make_json().items()) {}             // NG
  for (const Json& x : make_json().at(0).at(1)) {}        // NG
  for (const Json& x : make_json().at(0).at(1).at(2)) {}  // NG
  for (const Json& x : make_json().at(0)[1]) {}           // NG
  for (const int& x : make_holder().values()) {}          // NG
  for (const char& x : make_holder().text()) {}           // NG
  for (const int& x : make_holder().numbers()) {}         // NG
  for (const char& x : make_holder().text().substr(1)) {} // NG
  for (const int& x : make_plain()[0]) {}                 // NG
  for (const int& x : make_mutable().at(0)) {}            // NG
  for (const int& x : make_mutable()[0]) {}               // NG
}

void good(const std::string& s, const std::vector<int>& v) {
  const Json json = make_json();
  const Holder holder = make_holder();
  for (const Json& x : json.at(0)) {}           // OK
  for (const Json& x : json[0]) {}              // OK
  for (const int& x : json.items()) {}          // OK
  for (const Json& x : make_json()) {}          // OK
  for (const int& x : make_holder().copy()) {}  // OK
  for (const int& x : make_holder().data) {}    // OK
  for (const int& x : holder.values()) {}       // OK
  for (const Json& x : global_json().at(0)) {}  // OK
  for (const Json& x : global_json()[0]) {}     // OK
  for (const char& x : std::string_view(s).substr(1)) {} // OK
  for (const int& x : std::span(v).subspan(1)) {}        // OK
  for (const int& x : std::span(v).first(1)) {}          // OK
}
