#include "rurifs/fuse/mount_options.hpp"

#include <gtest/gtest.h>
#include <unistd.h>

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "rurifs/common/error.hpp"
#include "rurifs/common/logger.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/common/version.hpp"
#include "rurifs/fs/attr_policy.hpp"
#include "rurifs/fuse/fuse_adapter.hpp"

namespace rurifs {
namespace {

class Argv {
 public:
  explicit Argv(std::vector<const char*> args) : args_(std::move(args)) {}

  [[nodiscard]] int argc() const { return static_cast<int>(args_.size()); }
  [[nodiscard]] const char* const* argv() const { return args_.data(); }

 private:
  std::vector<const char*> args_;
};

std::string_view capacity_section() {
  const std::string_view text = MountOptions::help_text();
  const std::size_t start = text.find("capacity consumption on BD-R:\n");
  const std::size_t end = text.find("exit status:\n");
  if (start == std::string_view::npos || end == std::string_view::npos) {
    return {};
  }
  return text.substr(start, end - start);
}

// TU-51-01
TEST(MountOptionsTest, UsesDefaultsWhenNoOptionsAreGiven) {
  const Argv args({"rurifs", "/dev/sr0", "/mnt/bd"});

  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());

  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_EQ(opts->device_path, "/dev/sr0");
  EXPECT_EQ(opts->mountpoint, "/mnt/bd");
  EXPECT_EQ(opts->cache_size, std::size_t{256} * 1024 * 1024);
  EXPECT_DOUBLE_EQ(opts->attr_timeout_sec, 1.0);
  EXPECT_DOUBLE_EQ(opts->entry_timeout_sec, 1.0);
  EXPECT_EQ(opts->log_level, LogLevel::kInfo);
  EXPECT_EQ(opts->ready_timeout_sec, 90U);
}

// TU-51-03
TEST(MountOptionsTest, ParsesANumericUid) {
  const Argv args({"rurifs", "-o", "uid=1000", "/dev/sr0", "/mnt/bd"});

  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());

  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  ASSERT_TRUE(opts->force_uid.has_value());
  EXPECT_EQ(*opts->force_uid, 1000U);
}

// TU-51-04
TEST(MountOptionsTest, ResolvesAUserNameToUid) {
  const Argv args({"rurifs", "-o", "uid=root", "/dev/sr0", "/mnt/bd"});

  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());

  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  ASSERT_TRUE(opts->force_uid.has_value());
  EXPECT_EQ(*opts->force_uid, 0U);
}

// TU-51-05
TEST(MountOptionsTest, RejectsAnUnresolvableUserName) {
  const Argv args({"rurifs", "-o", "uid=no-such-user-rurifs", "/dev/sr0", "/mnt/bd"});

  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-51-06
TEST(MountOptionsTest, ParsesANumericGid) {
  const Argv args({"rurifs", "-o", "gid=1000", "/dev/sr0", "/mnt/bd"});

  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());

  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  ASSERT_TRUE(opts->force_gid.has_value());
  EXPECT_EQ(*opts->force_gid, 1000U);
}

// TU-51-07
TEST(MountOptionsTest, ResolvesAGroupNameToGid) {
  const Argv args({"rurifs", "-o", "gid=root", "/dev/sr0", "/mnt/bd"});

  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());

  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  ASSERT_TRUE(opts->force_gid.has_value());
  EXPECT_EQ(*opts->force_gid, 0U);
}

// TU-51-08
TEST(MountOptionsTest, RejectsAnUnresolvableGroupName) {
  const Argv args({"rurifs", "-o", "gid=no-such-group-rurifs", "/dev/sr0", "/mnt/bd"});

  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-51-09
TEST(MountOptionsTest, AppliesUmaskToBothFilesAndDirectoriesWhenNeitherMaskIsSet) {
  const Argv args({"rurifs", "-o", "umask=022", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);

  const AttrPolicy policy = opts->attr_policy();

  EXPECT_EQ(policy.file_mask, 022U);
  EXPECT_EQ(policy.dir_mask, 022U);
}

// TU-51-10
TEST(MountOptionsTest, PrefersFmaskOverUmaskForFiles) {
  const Argv args({"rurifs", "-o", "umask=022,fmask=077", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);

  const AttrPolicy policy = opts->attr_policy();

  EXPECT_EQ(policy.file_mask, 077U);
}

// TU-51-11
TEST(MountOptionsTest, PrefersDmaskOverUmaskForDirectories) {
  const Argv args({"rurifs", "-o", "umask=022,dmask=077", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);

  const AttrPolicy policy = opts->attr_policy();

  EXPECT_EQ(policy.dir_mask, 077U);
}

// TU-51-12
TEST(MountOptionsTest, RejectsAMaskWithNonOctalDigits) {
  const Argv args({"rurifs", "-o", "umask=089", "/dev/sr0", "/mnt/bd"});

  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-51-13
TEST(MountOptionsTest, RejectsAMaskThatExceeds0777) {
  const Argv args({"rurifs", "-o", "umask=1000", "/dev/sr0", "/mnt/bd"});

  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-51-14
TEST(MountOptionsTest, AcceptsAMaskOf0777) {
  const Argv args({"rurifs", "-o", "fmask=0777", "/dev/sr0", "/mnt/bd"});

  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());

  EXPECT_TRUE(result.has_value());
}

// TU-51-15
TEST(MountOptionsTest, ParsesCacheSizeWithMSuffix) {
  const Argv args({"rurifs", "-o", "cache_size=512M", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_EQ(opts->cache_size, std::size_t{512} * 1024 * 1024);
}

// TU-51-16
TEST(MountOptionsTest, ParsesCacheSizeWithKSuffix) {
  const Argv args({"rurifs", "-o", "cache_size=32768K", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_EQ(opts->cache_size, std::size_t{32} * 1024 * 1024);
}

// TU-51-17
TEST(MountOptionsTest, ParsesCacheSizeWithoutASuffix) {
  const Argv args({"rurifs", "-o", "cache_size=33554432", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_EQ(opts->cache_size, std::size_t{33554432});
}

// TU-51-18
TEST(MountOptionsTest, RejectsTheRemovedMetadataReadChunk) {
  const Argv args({"rurifs", "-o", "metadata_read_chunk=4M", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-51-54
TEST(MountOptionsTest, ParsesCacheSizeWithLowercaseKSuffix) {
  const Argv args({"rurifs", "-o", "cache_size=32768k", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_EQ(opts->cache_size, std::size_t{32} * 1024 * 1024);
}

// TU-51-55
TEST(MountOptionsTest, ParsesCacheSizeWithLowercaseMSuffix) {
  const Argv args({"rurifs", "-o", "cache_size=32m", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_EQ(opts->cache_size, std::size_t{32} * 1024 * 1024);
}

// TU-51-56
TEST(MountOptionsTest, ParsesCacheSizeWithUppercaseGSuffix) {
  const Argv args({"rurifs", "-o", "cache_size=1G", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_EQ(opts->cache_size, std::size_t{1024} * 1024 * 1024);
}

// TU-51-57
TEST(MountOptionsTest, ParsesCacheSizeWithLowercaseGSuffix) {
  const Argv args({"rurifs", "-o", "cache_size=1g", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_EQ(opts->cache_size, std::size_t{1024} * 1024 * 1024);
}

// TU-51-58
TEST(MountOptionsTest, RejectsAnEmptyCacheSize) {
  const Argv args({"rurifs", "-o", "cache_size=", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-51-59
TEST(MountOptionsTest, RejectsANonNumericCacheSize) {
  const Argv args({"rurifs", "-o", "cache_size=abc", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-51-60
TEST(MountOptionsTest, RejectsACacheSizeWithTrailingGarbage) {
  const Argv args({"rurifs", "-o", "cache_size=12a", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-51-61
TEST(MountOptionsTest, RejectsAnIntegerValueWithTrailingGarbage) {
  const Argv args({"rurifs", "-o", "ready_timeout=12abc", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-51-62
TEST(MountOptionsTest, RejectsANonNumericAttrTimeout) {
  const Argv args({"rurifs", "-o", "attr_timeout=notanumber", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-51-63
TEST(MountOptionsTest, RejectsANonOctalFmask) {
  const Argv args({"rurifs", "-o", "fmask=xyz", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-51-64
TEST(MountOptionsTest, ParsesLogLevelInfo) {
  const Argv args({"rurifs", "-o", "log_level=info", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_EQ(opts->log_level, LogLevel::kInfo);
}

// TU-51-22
TEST(MountOptionsTest, ParsesReadyTimeout) {
  const Argv args({"rurifs", "-o", "ready_timeout=30", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_EQ(opts->ready_timeout_sec, 30U);
}

// TU-51-25
TEST(MountOptionsTest, ParsesAttrTimeout) {
  const Argv args({"rurifs", "-o", "attr_timeout=2.5", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_DOUBLE_EQ(opts->attr_timeout_sec, 2.5);
}

// TU-51-26
TEST(MountOptionsTest, ParsesEntryTimeout) {
  const Argv args({"rurifs", "-o", "entry_timeout=3.5", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_DOUBLE_EQ(opts->entry_timeout_sec, 3.5);
}

// TU-51-29
TEST(MountOptionsTest, ParsesLogLevelError) {
  const Argv args({"rurifs", "-o", "log_level=error", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_EQ(opts->log_level, LogLevel::kError);
}

// TU-51-30
TEST(MountOptionsTest, ParsesLogLevelWarn) {
  const Argv args({"rurifs", "-o", "log_level=warn", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_EQ(opts->log_level, LogLevel::kWarn);
}

// TU-51-31
TEST(MountOptionsTest, ParsesLogLevelDebug) {
  const Argv args({"rurifs", "-o", "log_level=debug", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_EQ(opts->log_level, LogLevel::kDebug);
}

// TU-51-32
TEST(MountOptionsTest, ParsesLogLevelTrace) {
  const Argv args({"rurifs", "-o", "log_level=trace", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_EQ(opts->log_level, LogLevel::kTrace);
}

// TU-51-33
TEST(MountOptionsTest, RejectsAnUnknownLogLevel) {
  const Argv args({"rurifs", "-o", "log_level=bogus", "/dev/sr0", "/mnt/bd"});

  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-51-34
TEST(MountOptionsTest, ParsesAllowOther) {
  const Argv args({"rurifs", "-o", "allow_other", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_TRUE(opts->allow_other);
}

// TU-51-35
TEST(MountOptionsTest, AcceptsRoWithoutError) {
  const Argv args({"rurifs", "-o", "ro", "/dev/sr0", "/mnt/bd"});

  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());

  EXPECT_TRUE(result.has_value());
}

// TU-51-36
TEST(MountOptionsTest, ParsesLoadMedium) {
  const Argv args({"rurifs", "-o", "load_medium", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_TRUE(opts->load_medium);
}

// TU-51-37
TEST(MountOptionsTest, ParsesEjectOnUnmount) {
  const Argv args({"rurifs", "-o", "eject_on_unmount", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_TRUE(opts->eject_on_unmount);
}

// TU-51-112
TEST(MountOptionsTest, RejectsTheAbolishedIgnoreUnrecorded) {
  const Argv args({"rurifs", "-o", "ignore_unrecorded", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-51-39
TEST(MountOptionsTest, RejectsAnUnknownSuboption) {
  const Argv args({"rurifs", "-o", "no_such_option=1", "/dev/sr0", "/mnt/bd"});

  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-51-40
TEST(MountOptionsTest, RejectsASuboptionThatRequiresAValueWithoutOne) {
  const Argv args({"rurifs", "-o", "cache_size", "/dev/sr0", "/mnt/bd"});

  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-51-65
TEST(MountOptionsTest, SkipsAnEmptyTokenBetweenCommas) {
  const Argv args({"rurifs", "-o", "allow_other,,ro", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_TRUE(opts->allow_other);
}

// TU-51-66
TEST(MountOptionsTest, RejectsAnAttrTimeoutWithTrailingGarbage) {
  const Argv args({"rurifs", "-o", "attr_timeout=1.5xyz", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-51-41
TEST(MountOptionsTest, ParsesForegroundFlag) {
  const Argv args({"rurifs", "-f", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_TRUE(opts->foreground);
}

// TU-51-42
TEST(MountOptionsTest, DebugFlagImpliesForegroundAndTraceLevel) {
  const Argv args({"rurifs", "-d", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_TRUE(opts->foreground);
  EXPECT_TRUE(opts->debug);
  EXPECT_EQ(opts->log_level, LogLevel::kTrace);
}

// TU-51-43
TEST(MountOptionsTest, ParsesSingleThreadedFlag) {
  const Argv args({"rurifs", "-s", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_TRUE(opts->single_threaded);
}

// TU-51-47
TEST(MountOptionsTest, RejectsMinusOWithoutAFollowingValue) {
  const Argv args({"rurifs", "-o"});

  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-51-48
TEST(MountOptionsTest, ParsesTheAttachedMinusOForm) {
  const Argv args({"rurifs", "-oro,allow_other", "/dev/sr0", "/mnt/bd"});

  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());

  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_TRUE(opts->allow_other);
}

// TU-51-49
TEST(MountOptionsTest, RejectsAnUnknownLongOption) {
  const Argv args({"rurifs", "--bogus", "/dev/sr0", "/mnt/bd"});

  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-51-50
TEST(MountOptionsTest, RejectsAMissingMountpoint) {
  const Argv args({"rurifs", "/dev/sr0"});

  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-51-51
TEST(MountOptionsTest, RejectsTooManyPositionalArguments) {
  const Argv args({"rurifs", "/dev/sr0", "/extra", "/mnt/bd"});

  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-51-52
TEST(MountOptionsTest, FallsBackToTheEffectiveUidAndGid) {
  const Argv args({"rurifs", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);

  const AttrPolicy policy = opts->attr_policy();

  EXPECT_EQ(policy.fallback_uid, static_cast<std::uint32_t>(geteuid()));
  EXPECT_EQ(policy.fallback_gid, static_cast<std::uint32_t>(getegid()));
}

// TU-51-111
TEST(MountOptionsTest, RejectsTheRemovedInternalLimitOptions) {
  for (const std::string_view name : {"read_retries", "retry_backoff_ms", "retry_backoff_max_ms",
                                      "ua_retry_limit", "max_ad_chain", "max_extents_per_file"}) {
    const std::string option = std::string{name} + "=1";
    const Argv args({"rurifs", "-o", option.c_str(), "/dev/sr0", "/mnt/bd"});
    const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
    const Error* error = result.error_if_failed();
    ASSERT_NE(error, nullptr) << name;
    EXPECT_EQ(error->code, ErrorCode::kInvalidOption) << name;
  }
}

// TU-51-53
TEST(MountOptionsTest, HelpTextListsEveryOption) {
  const std::string_view help = MountOptions::help_text();

  for (const std::string_view name :
       {"log_level", "cache_size", "ready_timeout", "load_medium", "eject_on_unmount",
        "attr_timeout", "entry_timeout", "uid", "gid", "umask", "fmask", "dmask"}) {
    EXPECT_NE(help.find(name), std::string_view::npos) << "missing: " << name;
  }
}

// TU-51-67
TEST(MountOptionsTest, BuildFuseArgsIncludesDefaultPermissionsAndRoForAReadOnlyMount) {
  const Argv args({"rurifs", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);

  const std::vector<std::string> fuse_args = opts->build_fuse_args(false, "src");

  const auto o_it = std::ranges::find(fuse_args, "-o");
  ASSERT_NE(o_it, fuse_args.end());
  ASSERT_NE(o_it + 1, fuse_args.end());
  EXPECT_EQ(*(o_it + 1), "default_permissions,fsname=src,ro");
}

// TU-51-68
TEST(MountOptionsTest, BuildFuseArgsIncludesAllowOtherWhenSet) {
  const Argv args({"rurifs", "-o", "allow_other", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);

  const std::vector<std::string> fuse_args = opts->build_fuse_args(false, "src");

  const auto o_it = std::ranges::find(fuse_args, "-o");
  ASSERT_NE(o_it, fuse_args.end());
  ASSERT_NE(o_it + 1, fuse_args.end());
  EXPECT_EQ(*(o_it + 1), "default_permissions,fsname=src,ro,allow_other");
}

// TU-51-69
TEST(MountOptionsTest, BuildFuseArgsLeavesTheSingleThreadedFlagToTheCaller) {
  const Argv args({"rurifs", "-s", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);

  const std::vector<std::string> fuse_args = opts->build_fuse_args(false, "src");

  EXPECT_EQ(std::ranges::find(fuse_args, "-s"), fuse_args.end());
}

// TU-51-71
TEST(MountOptionsTest, BuildFuseArgsAreAcceptedByTheFuseSession) {
  const Argv args({"rurifs", "-s", "-d", "-o", "allow_other", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  std::vector<std::string> built = opts->build_fuse_args(false, "src");
  std::vector<char*> pointers;
  pointers.reserve(built.size());
  for (std::string& arg : built) {
    pointers.push_back(arg.data());
  }
  fuse_args session_args = FUSE_ARGS_INIT(static_cast<int>(pointers.size()), pointers.data());
  const fuse_lowlevel_ops ops{};

  {
    const std::unique_ptr<fuse_session, decltype(&fuse_session_destroy)> session(
        fuse_session_new(&session_args, &ops, sizeof(ops), nullptr), &fuse_session_destroy);

    EXPECT_NE(session.get(), nullptr);
  }
  fuse_opt_free_args(&session_args);
}

// TU-51-70
TEST(MountOptionsTest, BuildFuseArgsIncludesDebugFlag) {
  const Argv args({"rurifs", "-d", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);

  const std::vector<std::string> fuse_args = opts->build_fuse_args(false, "src");

  EXPECT_NE(std::ranges::find(fuse_args, "-d"), fuse_args.end());
}

// TU-51-72
TEST(MountOptionsTest, AcceptsOnlyMultiplesOf32MiBAsCacheSize) {
  for (const char* rejected : {"cache_size=1K", "cache_size=33554431", "cache_size=48M"}) {
    const Argv args({"rurifs", "-o", rejected, "/dev/sr0", "/mnt/bd"});
    const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
    const Error* error = result.error_if_failed();
    ASSERT_NE(error, nullptr) << rejected;
    EXPECT_EQ(error->code, ErrorCode::kInvalidOption) << rejected;
  }
  for (const char* accepted : {"cache_size=32M", "cache_size=64M"}) {
    const Argv args({"rurifs", "-o", accepted, "/dev/sr0", "/mnt/bd"});
    const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
    EXPECT_NE(result.value_or_null(), nullptr) << accepted;
  }
}

// TU-51-73
TEST(MountOptionsTest, AcceptsHelpWithoutADeviceOrMountpoint) {
  for (const char* flag : {"--help", "-h"}) {
    const Argv args({"rurifs", flag});
    const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
    const MountOptions* opts = result.value_or_null();
    ASSERT_NE(opts, nullptr) << flag;
    EXPECT_TRUE(opts->help_requested) << flag;
    EXPECT_FALSE(opts->version_requested) << flag;
  }
}

// TU-51-74
TEST(MountOptionsTest, AcceptsVersionWithoutADeviceOrMountpoint) {
  for (const char* flag : {"--version", "-V"}) {
    const Argv args({"rurifs", flag});
    const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
    const MountOptions* opts = result.value_or_null();
    ASSERT_NE(opts, nullptr) << flag;
    EXPECT_TRUE(opts->version_requested) << flag;
    EXPECT_FALSE(opts->help_requested) << flag;
  }
}

// TU-51-75
TEST(MountOptionsTest, AcceptsHelpTogetherWithValidOptions) {
  const Argv args({"rurifs", "--help", "-o", "cache_size=64M", "/dev/sr0", "/mnt/bd"});

  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());

  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_TRUE(opts->help_requested);
}

// TU-51-76
TEST(MountOptionsTest, RejectsABadOptionBeforeShowingTheVersion) {
  const Argv args({"rurifs", "--version", "-o", "bogus=1"});

  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-51-77
TEST(MountOptionsTest, HelpTextListsHelpAndVersionWithoutImage) {
  const std::string_view help = MountOptions::help_text();

  EXPECT_NE(help.find("       rurifs -h | --help | -V | --version\n"), std::string_view::npos);
  EXPECT_NE(help.find("  -h, --help "), std::string_view::npos);
  EXPECT_NE(help.find("  -V, --version "), std::string_view::npos);
  EXPECT_EQ(help.find("--image"), std::string_view::npos);
}

// TU-51-78
TEST(MountOptionsTest, VersionTextIsTheNameAndTheVersion) {
  EXPECT_EQ(MountOptions::version_text(), "rurifs " + std::string{kVersion} + "\n");
}

// TU-51-79
TEST(MountOptionsTest, RejectsTooManyArgumentsEvenWithHelp) {
  const Argv args({"rurifs", "--help", "a", "b", "c"});

  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-51-80
TEST(MountOptionsTest, RwRequestsAReadWriteMount) {
  const Argv args({"rurifs", "-o", "rw", "/dev/sr0", "/mnt/bd"});

  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());

  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_EQ(opts->access, AccessMode::kReadWrite);
}

// TU-51-81
TEST(MountOptionsTest, RoAfterRwRequestsAReadOnlyMount) {
  const Argv args({"rurifs", "-o", "rw,ro", "/dev/sr0", "/mnt/bd"});

  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());

  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_EQ(opts->access, AccessMode::kReadOnly);
}

// TU-51-82
TEST(MountOptionsTest, RwAfterRoRequestsAReadWriteMount) {
  const Argv args({"rurifs", "-o", "ro", "-o", "rw", "/dev/sr0", "/mnt/bd"});

  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());

  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_EQ(opts->access, AccessMode::kReadWrite);
}

// TU-51-83
TEST(MountOptionsTest, BuildFuseArgsOmitsRoForAWritableMount) {
  const MountOptions opts;

  const std::vector<std::string> fuse_args = opts.build_fuse_args(true, "src");

  const auto o_it = std::ranges::find(fuse_args, "-o");
  ASSERT_NE(o_it, fuse_args.end());
  ASSERT_NE(o_it + 1, fuse_args.end());
  EXPECT_EQ(*(o_it + 1), "default_permissions,fsname=src");
}

// TU-51-84
TEST(MountOptionsTest, HelpTextListsRw) {
  EXPECT_NE(MountOptions::help_text().find("  -o rw "), std::string_view::npos);
}

// TU-51-85
TEST(MountOptionsTest, LeavesTheAccessModeDefaultWithoutRoOrRw) {
  const Argv args({"rurifs", "/dev/sr0", "/mnt/bd"});

  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());

  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_EQ(opts->access, AccessMode::kDefault);
}

// TU-51-87
TEST(MountOptionsTest, HelpTextWarnsThatFsyncDoesNotWaitForTheDisc) {
  const std::string_view text = MountOptions::help_text();
  EXPECT_NE(text.find("fsync(2) does not wait until the data is recorded"), std::string_view::npos);
  EXPECT_NE(text.find("it synchronizes the host journal"), std::string_view::npos);
}

// TU-51-88
TEST(MountOptionsTest, HelpTextNamesAFailedWriteAtUnmountForExitStatusTwo) {
  EXPECT_NE(MountOptions::help_text().find("or writing at\n     unmount failed"),
            std::string_view::npos);
}

// TU-51-89
TEST(MountOptionsTest, ParsesDirtyLimit) {
  const Argv args({"rurifs", "-o", "dirty_limit=128K", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_EQ(opts->dirty_limit, 131072U);
}

// TU-51-90
TEST(MountOptionsTest, ParsesFlushInterval) {
  const Argv args({"rurifs", "-o", "flush_interval=60", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_EQ(opts->flush_interval_sec, 60U);
}

// TU-51-91
TEST(MountOptionsTest, RejectsADirtyLimitThatIsNotAMultipleOf64K) {
  const Argv args({"rurifs", "-o", "dirty_limit=100K", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  ASSERT_NE(result.error_if_failed(), nullptr);
  EXPECT_EQ(result.error_if_failed()->code, ErrorCode::kInvalidOption);
}

// TU-51-92
TEST(MountOptionsTest, RejectsADirtyLimitBelow64K) {
  const Argv args({"rurifs", "-o", "dirty_limit=0", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  ASSERT_NE(result.error_if_failed(), nullptr);
  EXPECT_EQ(result.error_if_failed()->code, ErrorCode::kInvalidOption);
}

// TU-51-93
TEST(MountOptionsTest, RejectsAZeroFlushInterval) {
  const Argv args({"rurifs", "-o", "flush_interval=0", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  ASSERT_NE(result.error_if_failed(), nullptr);
  EXPECT_EQ(result.error_if_failed()->code, ErrorCode::kInvalidOption);
}

// TU-51-94
TEST(MountOptionsTest, HelpTextListsTheFlushOptions) {
  const std::string_view text = MountOptions::help_text();
  EXPECT_NE(text.find("  dirty_limit="), std::string_view::npos);
  EXPECT_NE(text.find("  flush_interval="), std::string_view::npos);
}

// TU-51-95
TEST(MountOptionsTest, ParsesVerifyData) {
  const Argv args({"rurifs", "-o", "verify_data", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_TRUE(opts->verify_data);
}

// TU-51-96
TEST(MountOptionsTest, HelpTextListsVerifyData) {
  EXPECT_NE(MountOptions::help_text().find("  verify_data "), std::string_view::npos);
}

// 環境変数を差し替え、終わったら戻す
class ScopedEnvironment {
 public:
  ScopedEnvironment(const char* name, const char* value) : name_(name) {
    const char* saved = std::getenv(name);
    if (saved != nullptr) {
      saved_ = saved;
    }
    if (value == nullptr) {
      ::unsetenv(name);
    } else {
      ::setenv(name, value, 1);
    }
  }
  ScopedEnvironment(const ScopedEnvironment&) = delete;
  ScopedEnvironment& operator=(const ScopedEnvironment&) = delete;
  ScopedEnvironment(ScopedEnvironment&&) = delete;
  ScopedEnvironment& operator=(ScopedEnvironment&&) = delete;
  ~ScopedEnvironment() {
    if (saved_.has_value()) {
      ::setenv(name_, saved_->c_str(), 1);
    } else {
      ::unsetenv(name_);
    }
  }

 private:
  const char* name_;
  std::optional<std::string> saved_;
};

std::optional<MountOptions> parsed_of(std::initializer_list<const char*> arguments) {
  const Argv args(arguments);
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  return opts == nullptr ? std::nullopt : std::optional<MountOptions>{*opts};
}

// TU-51-97
TEST(MountOptionsTest, ParsesJournalDir) {
  const std::optional<MountOptions> opts =
      parsed_of({"rurifs", "-o", "journal_dir=/var/tmp/j", "/dev/sr0", "/mnt/bd"});
  ASSERT_TRUE(opts.has_value());
  EXPECT_EQ(opts->journal_dir, "/var/tmp/j");
}

// TU-51-98
TEST(MountOptionsTest, ParsesJournalLimit) {
  const std::optional<MountOptions> opts =
      parsed_of({"rurifs", "-o", "journal_limit=1G", "/dev/sr0", "/mnt/bd"});
  ASSERT_TRUE(opts.has_value());
  EXPECT_EQ(opts->journal_limit, std::size_t{1} << 30U);
}

// TU-51-99
TEST(MountOptionsTest, RejectsAJournalLimitBelow64M) {
  const Argv args({"rurifs", "-o", "journal_limit=32M", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-51-100
TEST(MountOptionsTest, AcceptsAJournalLimitOf64M) {
  const std::optional<MountOptions> opts =
      parsed_of({"rurifs", "-o", "journal_limit=64M", "/dev/sr0", "/mnt/bd"});
  ASSERT_TRUE(opts.has_value());
  EXPECT_EQ(opts->journal_limit, std::size_t{64} << 20U);
}

// TU-51-101
TEST(MountOptionsTest, DefaultsTheJournalToXdgStateHome) {
  const ScopedEnvironment state("XDG_STATE_HOME", "/state");
  const std::optional<MountOptions> opts = parsed_of({"rurifs", "/dev/sr0", "/mnt/bd"});
  ASSERT_TRUE(opts.has_value());
  EXPECT_EQ(opts->journal_dir, "/state/rurifs");
  EXPECT_EQ(opts->journal_limit, std::size_t{2} << 30U);
}

// TU-51-102
TEST(MountOptionsTest, DefaultsTheJournalToTheHomeWithoutXdgStateHome) {
  const ScopedEnvironment state("XDG_STATE_HOME", "");
  const ScopedEnvironment home("HOME", "/home/u");
  const std::optional<MountOptions> opts = parsed_of({"rurifs", "/dev/sr0", "/mnt/bd"});
  ASSERT_TRUE(opts.has_value());
  EXPECT_EQ(opts->journal_dir, "/home/u/.local/state/rurifs");
}

// TU-51-103
TEST(MountOptionsTest, LeavesTheJournalDirEmptyWithoutAHome) {
  const ScopedEnvironment state("XDG_STATE_HOME", nullptr);
  const ScopedEnvironment home("HOME", nullptr);
  const std::optional<MountOptions> opts = parsed_of({"rurifs", "/dev/sr0", "/mnt/bd"});
  ASSERT_TRUE(opts.has_value());
  EXPECT_TRUE(opts->journal_dir.empty());
}

// TU-51-104
TEST(MountOptionsTest, HelpTextListsTheJournalOptions) {
  const std::string_view text = MountOptions::help_text();
  EXPECT_NE(text.find("  journal_dir="), std::string_view::npos);
  EXPECT_NE(text.find("  journal_limit="), std::string_view::npos);
  EXPECT_NE(text.find("plain text"), std::string_view::npos);
  EXPECT_NE(text.find("bit-for-bit copy"), std::string_view::npos);
  EXPECT_NE(text.find("rewriting a used area in place"), std::string_view::npos);
}

// TU-51-105
TEST(MountOptionsTest, MakesARelativeJournalDirAbsolute) {
  const std::optional<MountOptions> opts =
      parsed_of({"rurifs", "-o", "journal_dir=state/./j", "/dev/sr0", "/mnt/bd"});
  ASSERT_TRUE(opts.has_value());
  EXPECT_EQ(opts->journal_dir, (std::filesystem::current_path() / "state" / "j").string());
}

// TU-51-106
TEST(MountOptionsTest, LeavesTheJournalDirEmptyWithAnEmptyHome) {
  const ScopedEnvironment state("XDG_STATE_HOME", nullptr);
  const ScopedEnvironment home("HOME", "");
  const std::optional<MountOptions> opts = parsed_of({"rurifs", "/dev/sr0", "/mnt/bd"});
  ASSERT_TRUE(opts.has_value());
  EXPECT_TRUE(opts->journal_dir.empty());
}

// TU-51-107
TEST(MountOptionsTest, ParsesPartialRecovery) {
  const std::optional<MountOptions> opts =
      parsed_of({"rurifs", "-o", "recovery=partial", "/dev/sr0", "/mnt/bd"});
  ASSERT_TRUE(opts.has_value());
  EXPECT_TRUE(opts->recovers_partially);
}

// TU-51-108
TEST(MountOptionsTest, DoesNotRecoverPartiallyByDefault) {
  const std::optional<MountOptions> opts = parsed_of({"rurifs", "/dev/sr0", "/mnt/bd"});
  ASSERT_TRUE(opts.has_value());
  EXPECT_FALSE(opts->recovers_partially);
}

// TU-51-109
TEST(MountOptionsTest, RejectsAnUnknownRecoveryValue) {
  EXPECT_FALSE(parsed_of({"rurifs", "-o", "recovery=full", "/dev/sr0", "/mnt/bd"}).has_value());
}

// TU-51-110
TEST(MountOptionsTest, HelpTextListsPartialRecovery) {
  EXPECT_NE(MountOptions::help_text().find("  recovery=partial"), std::string_view::npos);
}

// TU-51-113
TEST(MountOptionsTest, HelpTextHasASectionOnCapacityConsumptionOnBdR) {
  const std::string_view text = MountOptions::help_text();
  const std::size_t section = text.find("\n\ncapacity consumption on BD-R:\n");
  ASSERT_NE(section, std::string_view::npos);
  EXPECT_LT(text.find("\nrurifs mount options"), section);
  EXPECT_LT(section, text.find("\nexit status:\n"));
}

// TU-51-114
TEST(MountOptionsTest, HelpTextSaysRewritingDoesNotFreeSpaceOnBdR) {
  EXPECT_NE(
      capacity_section().find("rewriting a file does not free the space used by the old contents"),
      std::string_view::npos);
}

// TU-51-115
TEST(MountOptionsTest, HelpTextSaysDeletingDoesNotFreeSpaceOnBdR) {
  EXPECT_NE(capacity_section().find("deleting or shortening a file, or punching a hole with "
                                    "fallocate(2), does not\n    free space"),
            std::string_view::npos);
}

// TU-51-116
TEST(MountOptionsTest, HelpTextSaysTheRestOfAUnitIsLostOnBdR) {
  EXPECT_NE(capacity_section().find("data is recorded in units of 64 KiB, and the unused part of a "
                                    "unit cannot be\n    used later"),
            std::string_view::npos);
}

// TU-51-117
TEST(MountOptionsTest, HelpTextSaysDefragmentingDoesNotFreeSpaceOnBdR) {
  EXPECT_NE(capacity_section().find("rewriting a fragmented file to bring its parts together does "
                                    "not free the\n    original space"),
            std::string_view::npos);
}

// TU-51-118
TEST(MountOptionsTest, HelpTextSaysFillingAHoleUsesSpaceOnBdR) {
  EXPECT_NE(
      capacity_section().find("writing into a hole created by extending a file uses new space"),
      std::string_view::npos);
}

// TU-51-119
TEST(MountOptionsTest, HelpTextSaysFallocateDoesNotReserveOnBdR) {
  EXPECT_NE(capacity_section().find("does not reserve any"), std::string_view::npos);
}

// TU-51-120
TEST(MountOptionsTest, HelpTextExplainsHowTheVerificationIsSkippedOnEachDisc) {
  EXPECT_NE(MountOptions::help_text().find("VNR on BD-R, the Streaming bit on BD-RE"),
            std::string_view::npos);
}

}  // namespace
}  // namespace rurifs
