#include "blurayfs/common/result.hpp"

#include <gtest/gtest.h>

#include <memory>
#include <string>
#include <utility>

#include "blurayfs/common/error.hpp"

namespace blurayfs {
namespace {

Result<int> fail_with(ErrorCode code, std::string detail) {
  return Error{code, std::nullopt, std::nullopt, std::move(detail)};
}

Result<std::string> forward_error(const Result<int>& source) { return *source.error_if_failed(); }

// TU-01-01
TEST(ResultTest, ConstructsFromValueImplicitly) {
  const Result<int> result = 42;
  EXPECT_TRUE(static_cast<bool>(result));
  EXPECT_TRUE(result.has_value());

  const int* value = result.value_or_null();
  ASSERT_NE(value, nullptr);
  EXPECT_EQ(*value, 42);
}

// TU-01-02
TEST(ResultTest, ConstructsFromErrorImplicitly) {
  const Result<int> result = Error{
      .code = ErrorCode::kBadTagCrc, .sense = std::nullopt, .lba = std::nullopt, .detail = ""};
  EXPECT_FALSE(static_cast<bool>(result));
  EXPECT_FALSE(result.has_value());

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kBadTagCrc);
}

// TU-01-03
TEST(ResultTest, ValuePointerReachesMembers) {
  const Result<std::string> result = std::string{"x"};

  const std::string* text = result.value_or_null();
  ASSERT_NE(text, nullptr);
  EXPECT_EQ(text->size(), 1U);
}

// TU-01-04
TEST(ResultTest, MoveOnlyValueCanBeTakenOut) {
  Result<std::unique_ptr<int>> result = std::make_unique<int>(7);

  std::unique_ptr<int>* held = result.value_or_null();
  ASSERT_NE(held, nullptr);

  std::unique_ptr<int> taken = std::move(*held);
  ASSERT_NE(taken, nullptr);
  EXPECT_EQ(*taken, 7);
  EXPECT_EQ(*held, nullptr);
}

// TU-01-05
TEST(ResultTest, ErrorPropagatesToAnotherResultType) {
  const Result<int> source = fail_with(ErrorCode::kDeviceIo, "boom");
  const Result<std::string> forwarded = forward_error(source);

  const Error* error = forwarded.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
  EXPECT_EQ(error->detail, "boom");
}

// TU-01-06
TEST(ResultTest, VoidResultDefaultsToSuccess) {
  const Result<void> result;
  EXPECT_TRUE(static_cast<bool>(result));
  EXPECT_TRUE(result.has_value());
}

// TU-01-07
TEST(ResultTest, VoidResultCarriesError) {
  const Result<void> result =
      Error{.code = ErrorCode::kDeviceIo, .sense = std::nullopt, .lba = std::nullopt, .detail = ""};
  EXPECT_FALSE(static_cast<bool>(result));

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
}

// TU-01-13
TEST(ResultTest, ValuePointerIsNullWhenErrorIsHeld) {
  const Result<int> result = fail_with(ErrorCode::kDeviceIo, "boom");

  EXPECT_EQ(result.value_or_null(), nullptr);
}

// TU-01-14
TEST(ResultTest, ErrorPointerIsNullWhenValueIsHeld) {
  const Result<int> result = 42;

  EXPECT_EQ(result.error_if_failed(), nullptr);
}

// TU-01-15
TEST(ResultTest, NonConstValuePointerAllowsRewriting) {
  Result<int> result = 42;

  int* value = result.value_or_null();
  ASSERT_NE(value, nullptr);
  *value = 7;

  const int* rewritten = result.value_or_null();
  ASSERT_NE(rewritten, nullptr);
  EXPECT_EQ(*rewritten, 7);
}

// TU-01-16
TEST(ResultTest, VoidResultErrorPointerIsNullOnSuccess) {
  const Result<void> result;

  EXPECT_EQ(result.error_if_failed(), nullptr);
}

}  // namespace
}  // namespace blurayfs
