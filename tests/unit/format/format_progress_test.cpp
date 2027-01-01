#include "rurifs/format/format_progress.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <utility>

#include "rurifs/common/logger.hpp"

namespace rurifs {
namespace {

struct Fixture {
  explicit Fixture(bool is_interactive) : progress(out, logger, is_interactive) {
    auto owned = std::make_unique<MemorySink>(16);
    sink = owned.get();
    logger.add_sink(std::move(owned));
  }

  std::ostringstream out;
  Logger logger;
  MemorySink* sink = nullptr;
  FormatProgress progress;
};

// TU-77-01
TEST(FormatProgressTest, AnnouncesTheStagesOnATerminal) {
  // Given
  Fixture fixture(true);

  // When
  fixture.progress.begin_physical();
  fixture.progress.begin_logical();
  fixture.progress.finish();

  // Then
  EXPECT_EQ(fixture.out.str(),
            "physical format: in progress\nlogical format: in progress\nformat completed\n");
  EXPECT_TRUE(fixture.sink->records().empty());
}

// TU-77-02
TEST(FormatProgressTest, PrintsThePercentageOnATerminal) {
  // Given
  Fixture fixture(true);

  // When
  fixture.progress.report_physical(std::uint16_t{32768});

  // Then
  EXPECT_EQ(fixture.out.str(), "physical format: 50%\n");
}

// TU-77-03
TEST(FormatProgressTest, PrintsTheSamePercentageOnce) {
  // Given
  Fixture fixture(true);

  // When
  fixture.progress.report_physical(std::uint16_t{32768});
  fixture.progress.report_physical(std::uint16_t{32769});

  // Then
  EXPECT_EQ(fixture.out.str(), "physical format: 50%\n");
}

// TU-77-04
TEST(FormatProgressTest, PrintsNothingWithoutProgress) {
  // Given
  Fixture fixture(true);

  // When
  fixture.progress.report_physical(std::nullopt);

  // Then
  EXPECT_TRUE(fixture.out.str().empty());
}

// TU-77-05
TEST(FormatProgressTest, LogsTheStagesWithoutATerminal) {
  // Given
  Fixture fixture(false);

  // When
  fixture.progress.begin_physical();
  fixture.progress.report_physical(std::uint16_t{32768});
  fixture.progress.begin_logical();
  fixture.progress.finish();

  // Then
  EXPECT_TRUE(fixture.out.str().empty());
  const auto records = fixture.sink->records();
  ASSERT_EQ(records.size(), 3U);
  EXPECT_TRUE(records[0].starts_with("INFO"));
  EXPECT_NE(records[0].find("physical format"), std::string::npos);
  EXPECT_TRUE(records[1].starts_with("INFO"));
  EXPECT_NE(records[1].find("logical format"), std::string::npos);
  EXPECT_TRUE(records[2].starts_with("INFO"));
  EXPECT_NE(records[2].find("format completed"), std::string::npos);
}

}  // namespace
}  // namespace rurifs
