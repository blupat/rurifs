#include "rurifs/common/unmount_report.hpp"

#include <gtest/gtest.h>

#include <set>
#include <string_view>

namespace rurifs {
namespace {

// TU-121-01
TEST(UnmountReportTest, HasADifferentMessageForEachOutcome) {
  const std::set<std::string_view> messages{
      message_of(UnmountOutcome::kSucceeded), message_of(UnmountOutcome::kNotFlushed),
      message_of(UnmountOutcome::kMediumChanged), message_of(UnmountOutcome::kSessionFailed)};

  EXPECT_EQ(messages.size(), 4U);
}

// TU-121-02
TEST(UnmountReportTest, DoesNotReportSuccessForAnUnknownOutcome) {
  EXPECT_NE(message_of(static_cast<UnmountOutcome>(0xFF)), message_of(UnmountOutcome::kSucceeded));
}

// TU-121-03
TEST(UnmountReportTest, NamesEachSourceDifferently) {
  EXPECT_NE(unmount_endpoint_name("rurifs-1"), unmount_endpoint_name("rurifs-2"));
}

// TU-121-04
TEST(UnmountReportTest, MakesADifferentSourceEachTime) {
  EXPECT_NE(new_mount_source(), new_mount_source());
}

}  // namespace
}  // namespace rurifs
