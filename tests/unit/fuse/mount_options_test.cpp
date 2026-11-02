#include "blurayfs/fuse/mount_options.hpp"

#include <gtest/gtest.h>
#include <unistd.h>

#include <algorithm>
#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "blurayfs/common/error.hpp"
#include "blurayfs/common/logger.hpp"
#include "blurayfs/common/result.hpp"
#include "blurayfs/common/version.hpp"
#include "blurayfs/fs/attr_policy.hpp"
#include "blurayfs/fuse/fuse_adapter.hpp"

namespace blurayfs {
namespace {

class Argv {
 public:
  explicit Argv(std::vector<const char*> args) : args_(std::move(args)) {}

  [[nodiscard]] int argc() const { return static_cast<int>(args_.size()); }
  [[nodiscard]] const char* const* argv() const { return args_.data(); }

 private:
  std::vector<const char*> args_;
};

// TU-51-01
TEST(MountOptionsTest, UsesDefaultsWhenNoOptionsAreGiven) {
  const Argv args({"blurayfs", "/dev/sr0", "/mnt/bd"});

  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());

  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_EQ(opts->device_path, "/dev/sr0");
  EXPECT_EQ(opts->mountpoint, "/mnt/bd");
  EXPECT_FALSE(opts->image_path.has_value());
  EXPECT_EQ(opts->cache_size, std::size_t{256} * 1024 * 1024);
  EXPECT_DOUBLE_EQ(opts->attr_timeout_sec, 1.0);
  EXPECT_DOUBLE_EQ(opts->entry_timeout_sec, 1.0);
  EXPECT_EQ(opts->log_level, LogLevel::kInfo);
  EXPECT_EQ(opts->ready_timeout_sec, 90U);
}

// TU-51-02
TEST(MountOptionsTest, RejectsAnImageAndADevicePositionalTogether) {
  const Argv args({"blurayfs", "--image", "/tmp/x.img", "/dev/sr0", "/mnt/bd"});

  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-51-03
TEST(MountOptionsTest, ParsesANumericUid) {
  const Argv args({"blurayfs", "-o", "uid=1000", "/dev/sr0", "/mnt/bd"});

  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());

  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  ASSERT_TRUE(opts->force_uid.has_value());
  EXPECT_EQ(*opts->force_uid, 1000U);
}

// TU-51-04
TEST(MountOptionsTest, ResolvesAUserNameToUid) {
  const Argv args({"blurayfs", "-o", "uid=root", "/dev/sr0", "/mnt/bd"});

  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());

  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  ASSERT_TRUE(opts->force_uid.has_value());
  EXPECT_EQ(*opts->force_uid, 0U);
}

// TU-51-05
TEST(MountOptionsTest, RejectsAnUnresolvableUserName) {
  const Argv args({"blurayfs", "-o", "uid=no-such-user-blurayfs", "/dev/sr0", "/mnt/bd"});

  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-51-06
TEST(MountOptionsTest, ParsesANumericGid) {
  const Argv args({"blurayfs", "-o", "gid=1000", "/dev/sr0", "/mnt/bd"});

  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());

  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  ASSERT_TRUE(opts->force_gid.has_value());
  EXPECT_EQ(*opts->force_gid, 1000U);
}

// TU-51-07
TEST(MountOptionsTest, ResolvesAGroupNameToGid) {
  const Argv args({"blurayfs", "-o", "gid=root", "/dev/sr0", "/mnt/bd"});

  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());

  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  ASSERT_TRUE(opts->force_gid.has_value());
  EXPECT_EQ(*opts->force_gid, 0U);
}

// TU-51-08
TEST(MountOptionsTest, RejectsAnUnresolvableGroupName) {
  const Argv args({"blurayfs", "-o", "gid=no-such-group-blurayfs", "/dev/sr0", "/mnt/bd"});

  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-51-09
TEST(MountOptionsTest, AppliesUmaskToBothFilesAndDirectoriesWhenNeitherMaskIsSet) {
  const Argv args({"blurayfs", "-o", "umask=022", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);

  const AttrPolicy policy = opts->attr_policy();

  EXPECT_EQ(policy.file_mask, 022U);
  EXPECT_EQ(policy.dir_mask, 022U);
}

// TU-51-10
TEST(MountOptionsTest, PrefersFmaskOverUmaskForFiles) {
  const Argv args({"blurayfs", "-o", "umask=022,fmask=077", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);

  const AttrPolicy policy = opts->attr_policy();

  EXPECT_EQ(policy.file_mask, 077U);
}

// TU-51-11
TEST(MountOptionsTest, PrefersDmaskOverUmaskForDirectories) {
  const Argv args({"blurayfs", "-o", "umask=022,dmask=077", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);

  const AttrPolicy policy = opts->attr_policy();

  EXPECT_EQ(policy.dir_mask, 077U);
}

// TU-51-12
TEST(MountOptionsTest, RejectsAMaskWithNonOctalDigits) {
  const Argv args({"blurayfs", "-o", "umask=089", "/dev/sr0", "/mnt/bd"});

  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-51-13
TEST(MountOptionsTest, RejectsAMaskThatExceeds0777) {
  const Argv args({"blurayfs", "-o", "umask=1000", "/dev/sr0", "/mnt/bd"});

  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-51-14
TEST(MountOptionsTest, AcceptsAMaskOf0777) {
  const Argv args({"blurayfs", "-o", "fmask=0777", "/dev/sr0", "/mnt/bd"});

  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());

  EXPECT_TRUE(result.has_value());
}

// TU-51-15
TEST(MountOptionsTest, ParsesCacheSizeWithMSuffix) {
  const Argv args({"blurayfs", "-o", "cache_size=512M", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_EQ(opts->cache_size, std::size_t{512} * 1024 * 1024);
}

// TU-51-16
TEST(MountOptionsTest, ParsesCacheSizeWithKSuffix) {
  const Argv args({"blurayfs", "-o", "cache_size=32768K", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_EQ(opts->cache_size, std::size_t{32} * 1024 * 1024);
}

// TU-51-17
TEST(MountOptionsTest, ParsesCacheSizeWithoutASuffix) {
  const Argv args({"blurayfs", "-o", "cache_size=33554432", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_EQ(opts->cache_size, std::size_t{33554432});
}

// TU-51-18
TEST(MountOptionsTest, RejectsTheRemovedMetadataReadChunk) {
  const Argv args({"blurayfs", "-o", "metadata_read_chunk=4M", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-51-54
TEST(MountOptionsTest, ParsesCacheSizeWithLowercaseKSuffix) {
  const Argv args({"blurayfs", "-o", "cache_size=32768k", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_EQ(opts->cache_size, std::size_t{32} * 1024 * 1024);
}

// TU-51-55
TEST(MountOptionsTest, ParsesCacheSizeWithLowercaseMSuffix) {
  const Argv args({"blurayfs", "-o", "cache_size=32m", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_EQ(opts->cache_size, std::size_t{32} * 1024 * 1024);
}

// TU-51-56
TEST(MountOptionsTest, ParsesCacheSizeWithUppercaseGSuffix) {
  const Argv args({"blurayfs", "-o", "cache_size=1G", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_EQ(opts->cache_size, std::size_t{1024} * 1024 * 1024);
}

// TU-51-57
TEST(MountOptionsTest, ParsesCacheSizeWithLowercaseGSuffix) {
  const Argv args({"blurayfs", "-o", "cache_size=1g", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_EQ(opts->cache_size, std::size_t{1024} * 1024 * 1024);
}

// TU-51-58
TEST(MountOptionsTest, RejectsAnEmptyCacheSize) {
  const Argv args({"blurayfs", "-o", "cache_size=", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-51-59
TEST(MountOptionsTest, RejectsANonNumericCacheSize) {
  const Argv args({"blurayfs", "-o", "cache_size=abc", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-51-60
TEST(MountOptionsTest, RejectsACacheSizeWithTrailingGarbage) {
  const Argv args({"blurayfs", "-o", "cache_size=12a", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-51-61
TEST(MountOptionsTest, RejectsAReadRetriesValueWithTrailingGarbage) {
  const Argv args({"blurayfs", "-o", "read_retries=12abc", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-51-62
TEST(MountOptionsTest, RejectsANonNumericAttrTimeout) {
  const Argv args({"blurayfs", "-o", "attr_timeout=notanumber", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-51-63
TEST(MountOptionsTest, RejectsANonOctalFmask) {
  const Argv args({"blurayfs", "-o", "fmask=xyz", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-51-64
TEST(MountOptionsTest, ParsesLogLevelInfo) {
  const Argv args({"blurayfs", "-o", "log_level=info", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_EQ(opts->log_level, LogLevel::kInfo);
}

// TU-51-19
TEST(MountOptionsTest, ParsesReadRetries) {
  const Argv args({"blurayfs", "-o", "read_retries=5", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_EQ(opts->read_retries, 5U);
}

// TU-51-20
TEST(MountOptionsTest, ParsesRetryBackoffMs) {
  const Argv args({"blurayfs", "-o", "retry_backoff_ms=200", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_EQ(opts->retry_backoff_ms, 200U);
}

// TU-51-21
TEST(MountOptionsTest, ParsesRetryBackoffMaxMs) {
  const Argv args({"blurayfs", "-o", "retry_backoff_max_ms=3000", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_EQ(opts->retry_backoff_max_ms, 3000U);
}

// TU-51-22
TEST(MountOptionsTest, ParsesReadyTimeout) {
  const Argv args({"blurayfs", "-o", "ready_timeout=30", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_EQ(opts->ready_timeout_sec, 30U);
}

// TU-51-24
TEST(MountOptionsTest, ParsesUaRetryLimit) {
  const Argv args({"blurayfs", "-o", "ua_retry_limit=4", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_EQ(opts->ua_retry_limit, 4U);
}

// TU-51-25
TEST(MountOptionsTest, ParsesAttrTimeout) {
  const Argv args({"blurayfs", "-o", "attr_timeout=2.5", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_DOUBLE_EQ(opts->attr_timeout_sec, 2.5);
}

// TU-51-26
TEST(MountOptionsTest, ParsesEntryTimeout) {
  const Argv args({"blurayfs", "-o", "entry_timeout=3.5", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_DOUBLE_EQ(opts->entry_timeout_sec, 3.5);
}

// TU-51-27
TEST(MountOptionsTest, ParsesMaxExtentsPerFile) {
  const Argv args({"blurayfs", "-o", "max_extents_per_file=100", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_EQ(opts->max_extents_per_file, 100U);
}

// TU-51-28
TEST(MountOptionsTest, ParsesMaxAdChain) {
  const Argv args({"blurayfs", "-o", "max_ad_chain=10", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_EQ(opts->max_ad_chain, 10U);
}

// TU-51-29
TEST(MountOptionsTest, ParsesLogLevelError) {
  const Argv args({"blurayfs", "-o", "log_level=error", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_EQ(opts->log_level, LogLevel::kError);
}

// TU-51-30
TEST(MountOptionsTest, ParsesLogLevelWarn) {
  const Argv args({"blurayfs", "-o", "log_level=warn", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_EQ(opts->log_level, LogLevel::kWarn);
}

// TU-51-31
TEST(MountOptionsTest, ParsesLogLevelDebug) {
  const Argv args({"blurayfs", "-o", "log_level=debug", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_EQ(opts->log_level, LogLevel::kDebug);
}

// TU-51-32
TEST(MountOptionsTest, ParsesLogLevelTrace) {
  const Argv args({"blurayfs", "-o", "log_level=trace", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_EQ(opts->log_level, LogLevel::kTrace);
}

// TU-51-33
TEST(MountOptionsTest, RejectsAnUnknownLogLevel) {
  const Argv args({"blurayfs", "-o", "log_level=bogus", "/dev/sr0", "/mnt/bd"});

  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-51-34
TEST(MountOptionsTest, ParsesAllowOther) {
  const Argv args({"blurayfs", "-o", "allow_other", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_TRUE(opts->allow_other);
}

// TU-51-35
TEST(MountOptionsTest, AcceptsRoWithoutError) {
  const Argv args({"blurayfs", "-o", "ro", "/dev/sr0", "/mnt/bd"});

  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());

  EXPECT_TRUE(result.has_value());
}

// TU-51-36
TEST(MountOptionsTest, ParsesLoadMedium) {
  const Argv args({"blurayfs", "-o", "load_medium", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_TRUE(opts->load_medium);
}

// TU-51-37
TEST(MountOptionsTest, ParsesEjectOnUnmount) {
  const Argv args({"blurayfs", "-o", "eject_on_unmount", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_TRUE(opts->eject_on_unmount);
}

// TU-51-38
TEST(MountOptionsTest, ParsesIgnoreUnrecorded) {
  const Argv args({"blurayfs", "-o", "ignore_unrecorded", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_TRUE(opts->ignore_unrecorded);
}

// TU-51-39
TEST(MountOptionsTest, RejectsAnUnknownSuboption) {
  const Argv args({"blurayfs", "-o", "no_such_option=1", "/dev/sr0", "/mnt/bd"});

  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-51-40
TEST(MountOptionsTest, RejectsASuboptionThatRequiresAValueWithoutOne) {
  const Argv args({"blurayfs", "-o", "cache_size", "/dev/sr0", "/mnt/bd"});

  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-51-65
TEST(MountOptionsTest, SkipsAnEmptyTokenBetweenCommas) {
  const Argv args({"blurayfs", "-o", "allow_other,,ro", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_TRUE(opts->allow_other);
}

// TU-51-66
TEST(MountOptionsTest, RejectsAnAttrTimeoutWithTrailingGarbage) {
  const Argv args({"blurayfs", "-o", "attr_timeout=1.5xyz", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-51-41
TEST(MountOptionsTest, ParsesForegroundFlag) {
  const Argv args({"blurayfs", "-f", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_TRUE(opts->foreground);
}

// TU-51-42
TEST(MountOptionsTest, DebugFlagImpliesForegroundAndTraceLevel) {
  const Argv args({"blurayfs", "-d", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_TRUE(opts->foreground);
  EXPECT_TRUE(opts->debug);
  EXPECT_EQ(opts->log_level, LogLevel::kTrace);
}

// TU-51-43
TEST(MountOptionsTest, ParsesSingleThreadedFlag) {
  const Argv args({"blurayfs", "-s", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_TRUE(opts->single_threaded);
}

// TU-51-44
TEST(MountOptionsTest, ParsesImagePathAndLeavesDevicePathEmpty) {
  const Argv args({"blurayfs", "--image", "/tmp/x.img", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  ASSERT_TRUE(opts->image_path.has_value());
  EXPECT_EQ(*opts->image_path, "/tmp/x.img");
  EXPECT_TRUE(opts->device_path.empty());
  EXPECT_EQ(opts->mountpoint, "/mnt/bd");
}

// TU-51-45
TEST(MountOptionsTest, RejectsImageSpecifiedTwice) {
  const Argv args({"blurayfs", "--image", "/tmp/a.img", "--image", "/tmp/b.img", "/mnt/bd"});

  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-51-46
TEST(MountOptionsTest, RejectsImageWithoutAFollowingPath) {
  const Argv args({"blurayfs", "--image"});

  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-51-47
TEST(MountOptionsTest, RejectsMinusOWithoutAFollowingValue) {
  const Argv args({"blurayfs", "-o"});

  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-51-48
TEST(MountOptionsTest, ParsesTheAttachedMinusOForm) {
  const Argv args({"blurayfs", "-oro,allow_other", "/dev/sr0", "/mnt/bd"});

  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());

  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_TRUE(opts->allow_other);
}

// TU-51-49
TEST(MountOptionsTest, RejectsAnUnknownLongOption) {
  const Argv args({"blurayfs", "--bogus", "/dev/sr0", "/mnt/bd"});

  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-51-50
TEST(MountOptionsTest, RejectsAMissingMountpoint) {
  const Argv args({"blurayfs", "/dev/sr0"});

  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-51-51
TEST(MountOptionsTest, RejectsTooManyPositionalArguments) {
  const Argv args({"blurayfs", "/dev/sr0", "/extra", "/mnt/bd"});

  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-51-52
TEST(MountOptionsTest, FallsBackToTheEffectiveUidAndGid) {
  const Argv args({"blurayfs", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);

  const AttrPolicy policy = opts->attr_policy();

  EXPECT_EQ(policy.fallback_uid, static_cast<std::uint32_t>(geteuid()));
  EXPECT_EQ(policy.fallback_gid, static_cast<std::uint32_t>(getegid()));
}

// TU-51-53
TEST(MountOptionsTest, HelpTextListsEveryOption) {
  const std::string_view help = MountOptions::help_text();

  for (const std::string_view name :
       {"log_level", "cache_size", "read_retries", "retry_backoff_ms", "retry_backoff_max_ms",
        "ready_timeout", "load_medium", "eject_on_unmount", "ua_retry_limit", "attr_timeout",
        "entry_timeout", "ignore_unrecorded", "max_extents_per_file", "max_ad_chain", "uid", "gid",
        "umask", "fmask", "dmask"}) {
    EXPECT_NE(help.find(name), std::string_view::npos) << "missing: " << name;
  }
}

// TU-51-67
TEST(MountOptionsTest, BuildFuseArgsAlwaysIncludesDefaultPermissionsAndRo) {
  const Argv args({"blurayfs", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);

  const std::vector<std::string> fuse_args = opts->build_fuse_args();

  const auto o_it = std::ranges::find(fuse_args, "-o");
  ASSERT_NE(o_it, fuse_args.end());
  ASSERT_NE(o_it + 1, fuse_args.end());
  EXPECT_EQ(*(o_it + 1), "default_permissions,ro");
}

// TU-51-68
TEST(MountOptionsTest, BuildFuseArgsIncludesAllowOtherWhenSet) {
  const Argv args({"blurayfs", "-o", "allow_other", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);

  const std::vector<std::string> fuse_args = opts->build_fuse_args();

  const auto o_it = std::ranges::find(fuse_args, "-o");
  ASSERT_NE(o_it, fuse_args.end());
  ASSERT_NE(o_it + 1, fuse_args.end());
  EXPECT_EQ(*(o_it + 1), "default_permissions,ro,allow_other");
}

// TU-51-69
TEST(MountOptionsTest, BuildFuseArgsLeavesTheSingleThreadedFlagToTheCaller) {
  const Argv args({"blurayfs", "-s", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);

  const std::vector<std::string> fuse_args = opts->build_fuse_args();

  EXPECT_EQ(std::ranges::find(fuse_args, "-s"), fuse_args.end());
}

// TU-51-71
TEST(MountOptionsTest, BuildFuseArgsAreAcceptedByTheFuseSession) {
  const Argv args({"blurayfs", "-s", "-d", "-o", "allow_other", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  std::vector<std::string> built = opts->build_fuse_args();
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
  const Argv args({"blurayfs", "-d", "/dev/sr0", "/mnt/bd"});
  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);

  const std::vector<std::string> fuse_args = opts->build_fuse_args();

  EXPECT_NE(std::ranges::find(fuse_args, "-d"), fuse_args.end());
}

// TU-51-72
TEST(MountOptionsTest, AcceptsOnlyMultiplesOf32MiBAsCacheSize) {
  for (const char* rejected : {"cache_size=1K", "cache_size=33554431", "cache_size=48M"}) {
    const Argv args({"blurayfs", "-o", rejected, "/dev/sr0", "/mnt/bd"});
    const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
    const Error* error = result.error_if_failed();
    ASSERT_NE(error, nullptr) << rejected;
    EXPECT_EQ(error->code, ErrorCode::kInvalidOption) << rejected;
  }
  for (const char* accepted : {"cache_size=32M", "cache_size=64M"}) {
    const Argv args({"blurayfs", "-o", accepted, "/dev/sr0", "/mnt/bd"});
    const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
    EXPECT_NE(result.value_or_null(), nullptr) << accepted;
  }
}

// TU-51-73
TEST(MountOptionsTest, AcceptsHelpWithoutADeviceOrMountpoint) {
  for (const char* flag : {"--help", "-h"}) {
    const Argv args({"blurayfs", flag});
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
    const Argv args({"blurayfs", flag});
    const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());
    const MountOptions* opts = result.value_or_null();
    ASSERT_NE(opts, nullptr) << flag;
    EXPECT_TRUE(opts->version_requested) << flag;
    EXPECT_FALSE(opts->help_requested) << flag;
  }
}

// TU-51-75
TEST(MountOptionsTest, AcceptsHelpTogetherWithValidOptions) {
  const Argv args({"blurayfs", "--help", "-o", "cache_size=64M", "/dev/sr0", "/mnt/bd"});

  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());

  const MountOptions* opts = result.value_or_null();
  ASSERT_NE(opts, nullptr);
  EXPECT_TRUE(opts->help_requested);
}

// TU-51-76
TEST(MountOptionsTest, RejectsABadOptionBeforeShowingTheVersion) {
  const Argv args({"blurayfs", "--version", "-o", "bogus=1"});

  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-51-77
TEST(MountOptionsTest, HelpTextListsHelpVersionAndImage) {
  const std::string_view help = MountOptions::help_text();

  EXPECT_NE(help.find("       blurayfs -h | --help | -V | --version\n"), std::string_view::npos);
  EXPECT_NE(help.find("  -h, --help "), std::string_view::npos);
  EXPECT_NE(help.find("  -V, --version "), std::string_view::npos);
  EXPECT_NE(help.find("  --image <path> "), std::string_view::npos);
}

// TU-51-78
TEST(MountOptionsTest, VersionTextIsTheNameAndTheVersion) {
  EXPECT_EQ(MountOptions::version_text(), "blurayfs " + std::string{kVersion} + "\n");
}

// TU-51-79
TEST(MountOptionsTest, RejectsTooManyArgumentsEvenWithHelp) {
  const Argv args({"blurayfs", "--help", "a", "b", "c"});

  const Result<MountOptions> result = MountOptions::parse(args.argc(), args.argv());

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

}  // namespace
}  // namespace blurayfs
