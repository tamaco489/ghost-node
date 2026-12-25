#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace ghost::scenario {

struct UserRange {
  std::int64_t first;
  std::int64_t last;
};

// シナリオテストの各ファイルが使うユーザーの範囲。ほかのファイルが変えた状態に
// 頼らないように、自分の範囲のユーザーだけを使う。
//
// ファイルを足したら、20 人か 10 人の範囲を 1 つ選び、定数を 1 行足して、
// kUserRanges にも並べる。
//
// - 1〜60: 決まった状態のデータが要るテストのために空けておく
// - 61〜500: 各ファイルに割り当てる
// - 501〜1000: 同時に送るテスト (kConcurrentUsers) で使う
// - 1001 以降: 負荷に使う。テストでは、状態を変えずに読むだけにする
//
// 1〜1000 のトークンの期限は、データを入れた時点では切れていない。
inline constexpr UserRange kTokenRefreshUsers{.first = 61, .last = 80};
inline constexpr UserRange kAdminStateUsers{.first = 81, .last = 100};
inline constexpr UserRange kReservationUsers{.first = 101, .last = 120};
inline constexpr UserRange kUsersMeUsers{.first = 121, .last = 140};
inline constexpr UserRange kAdminTokensUsers{.first = 141, .last = 160};
inline constexpr UserRange kWalletStaminaUsers{.first = 161, .last = 180};
inline constexpr UserRange kLoginBonusUsers{.first = 191, .last = 200};
inline constexpr UserRange kFaultsUsers{.first = 201, .last = 220};
inline constexpr UserRange kFriendRequestUsers{.first = 221, .last = 240};
inline constexpr UserRange kLimitedItemUsers{.first = 241, .last = 260};
inline constexpr UserRange kRaidUsers{.first = 261, .last = 280};
inline constexpr UserRange kGuildUsers{.first = 281, .last = 300};
inline constexpr UserRange kReceiptUsers{.first = 321, .last = 340};
inline constexpr UserRange kItemUseUsers{.first = 341, .last = 360};
inline constexpr UserRange kRoomUsers{.first = 361, .last = 380};
inline constexpr UserRange kDonationUsers{.first = 381, .last = 400};
inline constexpr UserRange kRankingUsers{.first = 301, .last = 320};
inline constexpr UserRange kPurchaseUsers{.first = 401, .last = 420};
inline constexpr UserRange kGachaUsers{.first = 421, .last = 440};
inline constexpr UserRange kPresentUsers{.first = 441, .last = 460};
inline constexpr UserRange kSynthesisUsers{.first = 461, .last = 480};
inline constexpr UserRange kPaidCurrencyUsers{.first = 181, .last = 190};
inline constexpr UserRange kQuestUsers{.first = 481, .last = 500};

inline constexpr std::array kUserRanges{
    kTokenRefreshUsers, kAdminStateUsers,    kReservationUsers,
    kUsersMeUsers,      kAdminTokensUsers,   kWalletStaminaUsers,
    kFaultsUsers,       kFriendRequestUsers, kLimitedItemUsers,
    kRaidUsers,         kGuildUsers,         kRankingUsers,
    kReceiptUsers,      kItemUseUsers,       kRoomUsers,
    kDonationUsers,     kPurchaseUsers,      kPresentUsers,
    kSynthesisUsers,    kLoginBonusUsers,    kPaidCurrencyUsers,
    kQuestUsers,        kGachaUsers};

// 同時に送るテストで使う 500 人。どのファイルのテストも同じ人を使うので、
// 始める前に、使う状態を戻す。
inline constexpr UserRange kConcurrentUsers{.first = 501, .last = 1000};

// どの範囲も 61〜500 に入り、互いに重ならないか。
consteval bool are_valid_user_ranges() {
  for (std::size_t i = 0; i < kUserRanges.size(); ++i) {
    const UserRange& range = kUserRanges.at(i);
    if (range.first < 61 || range.last > 500 || range.first > range.last) {
      return false;
    }
    for (std::size_t j = 0; j < i; ++j) {
      const UserRange& other = kUserRanges.at(j);
      if (range.first <= other.last && other.first <= range.last) {
        return false;
      }
    }
  }
  return true;
}
static_assert(are_valid_user_ranges());

// 決まった件数のデータを持つユーザー。どのファイルからも、状態を変えずに読む
// だけにする。
inline constexpr std::int64_t kManyHistoriesUser = 21;
inline constexpr std::int64_t kManyInventoriesUser = 41;

}  // namespace ghost::scenario
