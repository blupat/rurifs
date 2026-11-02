#include "blurayfs/common/parse_failure.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <optional>
#include <set>
#include <string_view>

#include "blurayfs/common/error.hpp"
#include "blurayfs/common/types.hpp"

namespace blurayfs {
namespace {

constexpr std::array kAllActions = {FailureAction::kSkipped, FailureAction::kExcluded,
                                    FailureAction::kTruncated, FailureAction::kContinued};

bool is_ascii(std::string_view text) {
  for (const char character : text) {
    const auto value = static_cast<unsigned char>(character);
    if (value < 0x20U) {
      return false;
    }
    if (value > 0x7EU) {
      return false;
    }
  }
  return true;
}

ParseFailure make_failure(std::uint32_t block_number) {
  return ParseFailure{.location = LogicalBlockAddress{block_number, 0},
                      .descriptor = "FileEntry",
                      .error = ErrorCode::kBadTagCrc,
                      .action = FailureAction::kSkipped,
                      .path = std::nullopt,
                      .detail = "tag crc mismatch"};
}

// TU-05-01
TEST(ParseFailureLogTest, EmptyLogReportsNothingRecorded) {
  const ParseFailureLog log(4);
  EXPECT_TRUE(log.empty());
  EXPECT_EQ(log.total(), 0U);
  EXPECT_FALSE(log.truncated());
  EXPECT_TRUE(log.entries().empty());
}

// TU-05-02
TEST(ParseFailureLogTest, KeepsEveryEntryBelowCapacity) {
  ParseFailureLog log(4);
  for (std::uint32_t index = 0; index < 3; ++index) {
    log.record(make_failure(index));
  }

  EXPECT_FALSE(log.empty());
  EXPECT_EQ(log.entries().size(), 3U);
  EXPECT_EQ(log.total(), 3U);
  EXPECT_FALSE(log.truncated());
}

// TU-05-03
TEST(ParseFailureLogTest, CountsEntriesDiscardedBeyondCapacity) {
  ParseFailureLog log(2);
  for (std::uint32_t index = 0; index < 5; ++index) {
    log.record(make_failure(index));
  }

  EXPECT_EQ(log.entries().size(), 2U);
  EXPECT_EQ(log.total(), 5U);
  EXPECT_TRUE(log.truncated());
  // 捨てるのは新しい方。最初に記録した 2 件が残る。
  EXPECT_EQ(log.entries().front().location.logical_block_number, 0U);
  EXPECT_EQ(log.entries().back().location.logical_block_number, 1U);
}

// TU-05-04
TEST(ParseFailureLogTest, ZeroCapacityCountsWithoutKeeping) {
  ParseFailureLog log(0);
  log.record(make_failure(7));

  EXPECT_TRUE(log.entries().empty());
  EXPECT_EQ(log.total(), 1U);
  EXPECT_FALSE(log.empty());
  EXPECT_TRUE(log.truncated());
}

// TU-05-05
TEST(ParseFailureLogTest, RecordedEntryKeepsEveryField) {
  ParseFailureLog log(4);
  ParseFailure failure = make_failure(42);
  failure.location.partition_reference_number = 1;
  failure.path = "/BDMV/index.bdmv";
  log.record(failure);

  ASSERT_EQ(log.entries().size(), 1U);
  const ParseFailure& stored = log.entries().front();
  EXPECT_EQ(stored.location.logical_block_number, 42U);
  EXPECT_EQ(stored.location.partition_reference_number, 1U);
  EXPECT_EQ(stored.descriptor, "FileEntry");
  EXPECT_EQ(stored.error, ErrorCode::kBadTagCrc);
  EXPECT_EQ(stored.action, FailureAction::kSkipped);
  ASSERT_TRUE(stored.path.has_value());
  EXPECT_EQ(*stored.path, "/BDMV/index.bdmv");
  EXPECT_EQ(stored.detail, "tag crc mismatch");
}

// TU-05-06
TEST(FailureActionTest, ToStringReturnsDistinctNonEmptyAsciiNames) {
  std::set<std::string_view> names;
  for (const FailureAction action : kAllActions) {
    const std::string_view name = to_string(action);
    EXPECT_FALSE(name.empty());
    EXPECT_TRUE(is_ascii(name)) << name;
    EXPECT_TRUE(names.insert(name).second) << "duplicated name: " << name;
  }
  EXPECT_EQ(names.size(), kAllActions.size());
}

// FailureAction の基底型は std::uint8_t なので、任意の 8 bit 値が有効な値である。
// TU-05-07
TEST(FailureActionTest, ToStringReturnsFallbackForUnlistedValue) {
  EXPECT_EQ(to_string(static_cast<FailureAction>(0xFFU)), "unknown");
}

}  // namespace
}  // namespace blurayfs
