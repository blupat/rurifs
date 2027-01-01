#include "rurifs/common/version.hpp"

#include <gtest/gtest.h>

#include <string_view>

namespace rurifs {
namespace {

// TU-63-01
TEST(VersionTest, MatchesTheProjectVersion) {
  ASSERT_FALSE(kVersion.empty());
  EXPECT_EQ(kVersion, std::string_view{RURIFS_EXPECTED_VERSION});
}

}  // namespace
}  // namespace rurifs
