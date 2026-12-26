#include "ghost/auth/token.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <limits>
#include <optional>
#include <string>

namespace ghost::auth {
namespace {

TEST(TokenTest, ReadsUserId) {
  EXPECT_EQ(parse_authorization("Bearer user-1"), 1);
  EXPECT_EQ(parse_authorization("Bearer user-1020"), 1020);
  EXPECT_EQ(parse_refresh_token("refresh-1"), 1);

  constexpr std::int64_t kMax = std::numeric_limits<std::int64_t>::max();
  EXPECT_EQ(parse_authorization("Bearer user-" + std::to_string(kMax)), kMax);
  EXPECT_EQ(parse_refresh_token("refresh-" + std::to_string(kMax)), kMax);
}

TEST(TokenTest, RejectsInvalidUserId) {
  for (const std::string user_id : {"",
                                    "0",
                                    "-1",
                                    "+1",
                                    "01",
                                    "00",
                                    " 1",
                                    "1 ",
                                    "\t1",
                                    "1\t",
                                    " ",
                                    "abc",
                                    "1a",
                                    "1-",
                                    "1.0",
                                    "1e3",
                                    "0x1",
                                    "1,2",
                                    "１",
                                    "9223372036854775808",
                                    "18446744073709551617",
                                    "100000000000000000000000000000"}) {
    SCOPED_TRACE("[" + user_id + "]");
    EXPECT_EQ(parse_authorization("Bearer user-" + user_id), std::nullopt);
    EXPECT_EQ(parse_refresh_token("refresh-" + user_id), std::nullopt);
  }
  const std::string with_nul("1\0", 2);
  EXPECT_EQ(parse_authorization("Bearer user-" + with_nul), std::nullopt);
  EXPECT_EQ(parse_refresh_token("refresh-" + with_nul), std::nullopt);
}

TEST(TokenTest, IgnoresCaseOfSchemeOnly) {
  for (const std::string scheme : {"Bearer", "bearer", "BEARER", "bEaReR"}) {
    SCOPED_TRACE(scheme);
    EXPECT_EQ(parse_authorization(scheme + " user-7"), 7);
    EXPECT_EQ(parse_authorization(scheme + " User-7"), std::nullopt);
    EXPECT_EQ(parse_authorization(scheme + " USER-7"), std::nullopt);
  }
  EXPECT_EQ(parse_refresh_token("Refresh-7"), std::nullopt);
}

TEST(TokenTest, AllowsSpacesAfterScheme) {
  EXPECT_EQ(parse_authorization("Bearer   user-7"), 7);
}

TEST(TokenTest, RejectsOtherForms) {
  for (const std::string value :
       {"", " ", "Bearer", "Bearer ", "user-7", " Bearer user-7",
        "Beareruser-7", "Bearer\tuser-7", "Bearer: user-7", "Bearers user-7",
        "Beare user-7", "Basic user-7", "Bearer 7", "Bearer user7",
        "Bearer user", "Bearer refresh-7", "Bearer xuser-7",
        "Bearer user-7 user-8", "Bearer user-7, Bearer user-7"}) {
    SCOPED_TRACE("[" + value + "]");
    EXPECT_EQ(parse_authorization(value), std::nullopt);
  }
  for (const std::string token :
       {"", "7", "refresh", "refresh7", "user-7", "xrefresh-7", " refresh-7",
        "Bearer refresh-7"}) {
    SCOPED_TRACE("[" + token + "]");
    EXPECT_EQ(parse_refresh_token(token), std::nullopt);
  }
}

TEST(TokenTest, MakesTokensThatCanBeRead) {
  EXPECT_EQ(make_access_token(1020), "user-1020");
  EXPECT_EQ(make_refresh_token(1020), "refresh-1020");
  EXPECT_EQ(parse_refresh_token(make_refresh_token(1020)), 1020);
  EXPECT_EQ(parse_authorization("Bearer " + make_access_token(1020)), 1020);
}

}  // namespace
}  // namespace ghost::auth
