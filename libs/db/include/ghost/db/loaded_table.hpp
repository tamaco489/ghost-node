#pragma once

#include <string>

#include "ghost/db/connection.hpp"
#include "ghost/db/value.hpp"

// データを投入した表を、起動のときに読むための部品。
namespace ghost::db {

// データの入れ方を案内して、起動を止める std::runtime_error を投げる。
// reason は、足りないものを書いた、句点のない文。
[[noreturn]] void throw_no_data(const std::string& reason);

// 引数のない sql を流す。
// 表がなければ、missing を reason にして throw_no_data を呼ぶ。
// ほかの失敗は、Error をそのまま投げる。確定はしない。
[[nodiscard]] Result execute_on_loaded_table(Transaction& transaction,
                                             const std::string& sql,
                                             const std::string& missing);

}  // namespace ghost::db
