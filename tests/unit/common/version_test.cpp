#include "blurayfs/common/version.hpp"

#include <gtest/gtest.h>

#include <string_view>

namespace blurayfs {
namespace {

// TU-63-01
TEST(VersionTest, MatchesTheProjectVersion) {
  ASSERT_FALSE(kVersion.empty());
  EXPECT_EQ(kVersion, std::string_view{BLURAYFS_EXPECTED_VERSION});
}

}  // namespace
}  // namespace blurayfs
