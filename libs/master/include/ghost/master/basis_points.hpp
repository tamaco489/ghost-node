#pragma once

#include <cstdint>

namespace ghost::master {

// 万分率の分母。マスターの確率と成功率は、この値を 100% にする。
inline constexpr std::int32_t kBasisPoints = 10'000;

}  // namespace ghost::master
