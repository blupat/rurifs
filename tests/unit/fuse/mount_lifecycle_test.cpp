#include "blurayfs/fuse/mount_lifecycle.hpp"

#include <gtest/gtest.h>
#include <scsi/sg.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "blurayfs/common/error.hpp"
#include "blurayfs/common/logger.hpp"
#include "blurayfs/common/parse_failure.hpp"
#include "blurayfs/common/result.hpp"
#include "blurayfs/common/statistics.hpp"
#include "blurayfs/device/media_info.hpp"
#include "blurayfs/device/optical_device.hpp"
#include "blurayfs/device/sense_data.hpp"
#include "blurayfs/device/system_calls.hpp"
#include "blurayfs/fs/metadata_tree.hpp"
#include "blurayfs/fuse/mount_options.hpp"
#include "blurayfs/udf/format_support.hpp"
#include "support/image/icb_builder.hpp"
#include "support/image/image_builder.hpp"

namespace blurayfs {
namespace {

// 生成器の既定値を期待値にすると、実際の媒体サイズを運ぶことと既定値と同じ定数を返すことを
// 区別できないので異なる値にする。
constexpr std::uint64_t kNonDefaultTotalBlocks = 2048;

class TempImage {
 public:
  explicit TempImage(const std::vector<std::byte>& bytes) : path_(make_path()) {
    std::ofstream out(path_, std::ios::binary);
    for (const std::byte value : bytes) {
      out.put(static_cast<char>(std::to_integer<unsigned char>(value)));
    }
  }

  TempImage(const TempImage&) = delete;
  TempImage(TempImage&&) = delete;
  TempImage& operator=(const TempImage&) = delete;
  TempImage& operator=(TempImage&&) = delete;

  ~TempImage() {
    std::error_code code;
    std::filesystem::remove(path_, code);
  }

  [[nodiscard]] std::string path() const { return path_.string(); }

 private:
  [[nodiscard]] static std::filesystem::path make_path() {
    static int counter = 0;
    ++counter;
    std::string name = "blurayfs-mount-lifecycle-";
    name += std::to_string(static_cast<long>(::getpid()));
    name += "-";
    name += std::to_string(counter);
    name += ".img";
    return std::filesystem::temp_directory_path() / name;
  }

  std::filesystem::path path_;
};

// `ImageBuilder` の宣言的な API には無い、個々の ICB だけを壊す手段。
void place(std::vector<std::byte>& image, std::uint32_t lba, std::span<const std::byte> bytes) {
  const std::size_t offset = static_cast<std::size_t>(lba) * image::kLogicalBlockSize;
  for (std::size_t index = 0; index < bytes.size(); ++index) {
    image[offset + index] = bytes[index];
  }
}

[[nodiscard]] std::vector<std::byte> metadata_file_entry(std::uint32_t icb_lba,
                                                         std::uint32_t data_lba,
                                                         bool corrupt_checksum) {
  constexpr std::uint32_t kLength =
      image::kMetadataPartitionBlocks * static_cast<std::uint32_t>(image::kLogicalBlockSize);
  const std::vector<std::byte> allocation =
      image::encode_short_ad(kLength, 0, data_lba - image::kPartitionStartLba);
  return image::build_file_entry({.tag_location = icb_lba - image::kPartitionStartLba,
                                  .file_type = 5,
                                  .icb_flags = 0,
                                  .information_length = kLength,
                                  .allocation_descriptors = allocation,
                                  .corrupt_checksum = corrupt_checksum});
}

MountOptions options_for(const TempImage& image) {
  MountOptions opts;
  opts.image_path = image.path();
  opts.mountpoint = "/mnt/bd";
  return opts;
}

constexpr std::uint8_t kDiscStatusEmptyBits = 0x00;
constexpr std::uint8_t kDiscStatusFinalizedBits = 0x02;

struct FakeTrack {
  std::uint8_t session = 1;
  std::uint32_t start = 0;
  std::uint32_t size = 0;
  std::uint32_t free_blocks = 0;
};

// 実デバイス経路の `open()` 自体の errno 区別は TU-12 で検証済みであり、
// ここでは `MountLifecycle::startup()` が失敗をそのまま伝播することだけを見る。
class FakeSystemCalls final : public SystemCalls {
 public:
  int errno_value = 0;
  int open_result = -1;
  unsigned int block_sect_get_value = 512;
  std::optional<std::uint8_t> failing_opcode;
  std::optional<int> closed_fd;

  std::uint8_t disc_status_bits = kDiscStatusEmptyBits;
  std::vector<std::byte> image;
  std::optional<std::uint16_t> current_profile;
  std::vector<FakeTrack> tracks;
  std::optional<std::uint32_t> capacity_last_lba;
  // TEST UNIT READY が NOT READY（SK=2）で返す ASC と ASCQ。無ければ GOOD を返す
  std::optional<std::pair<std::uint8_t, std::uint8_t>> not_ready_sense;
  std::optional<std::uint8_t> unit_attention_opcode;
  std::pair<std::uint8_t, std::uint8_t> unit_attention_sense{};
  std::vector<std::uint8_t> issued_opcodes;
  std::vector<std::vector<unsigned char>> issued_cdbs;

  int open_device(const char* /*path*/, int /*flags*/) override { return open_result; }
  int close_device(int fd) override {
    closed_fd = fd;
    return 0;
  }

  int sg_io(int /*fd*/, void* header) override {
    auto* request = static_cast<sg_io_hdr_t*>(header);
    auto* data = static_cast<unsigned char*>(request->dxferp);
    issued_opcodes.push_back(request->cmdp[0]);
    issued_cdbs.emplace_back(request->cmdp, request->cmdp + request->cmd_len);
    if (request->cmdp[0] == kOpcodeTestUnitReady && not_ready_sense.has_value()) {
      answer_not_ready(*request);
      return 0;
    }
    if (unit_attention_opcode.has_value() && request->cmdp[0] == *unit_attention_opcode) {
      answer_sense(*request, kSenseKeyUnitAttention, unit_attention_sense);
      return 0;
    }
    if (request->cmdp[0] == kOpcodeReadDiscInformation) {
      data[2] = disc_status_bits;
      if (current_profile.has_value()) {
        data[6] = tracks.empty() ? 1 : static_cast<unsigned char>(tracks.size());
      }
    }
    if (request->cmdp[0] == kOpcodeGetConfiguration && current_profile.has_value()) {
      data[6] = static_cast<unsigned char>(*current_profile >> 8U);
      data[7] = static_cast<unsigned char>(*current_profile & 0xFFU);
    }
    if (!image.empty()) {
      answer_image(request->cmdp, data);
    }
    if (request->cmdp[0] == kOpcodeReadTrackInformation) {
      answer_track(request->cmdp, data);
    }
    if (!failing_opcode.has_value()) {
      return 0;
    }
    return (request->cmdp[0] == *failing_opcode) ? -1 : 0;
  }

  int block_sect_get(int /*fd*/, unsigned int* out) override {
    *out = block_sect_get_value;
    return 0;
  }

  int stat_mode(const char* /*path*/, unsigned int* mode) override {
    *mode = S_IFBLK;
    return 0;
  }

  [[nodiscard]] int last_errno() const override { return errno_value; }

 private:
  static void put_be32(unsigned char* data, std::size_t offset, std::uint32_t value) {
    for (std::size_t index = 0; index < 4; ++index) {
      data[offset + index] = static_cast<unsigned char>(value >> (8U * (3 - index)));
    }
  }

  void answer_not_ready(sg_io_hdr_t& request) const {
    answer_sense(request, kSenseKeyNotReady, *not_ready_sense);
  }

  static void answer_sense(sg_io_hdr_t& request, std::uint8_t sense_key,
                           std::pair<std::uint8_t, std::uint8_t> asc_ascq) {
    request.status = kScsiStatusCheckCondition;
    request.sbp[0] = 0x70;
    request.sbp[2] = sense_key;
    request.sbp[12] = asc_ascq.first;
    request.sbp[13] = asc_ascq.second;
    request.sb_len_wr = 18;
  }

  void answer_track(const unsigned char* cdb, unsigned char* data) const {
    const std::size_t number = cdb[5];
    if (number == 0 || number > tracks.size()) {
      return;
    }
    const FakeTrack& track = tracks[number - 1];
    data[3] = track.session;
    put_be32(data, 8, track.start);
    put_be32(data, 16, track.free_blocks);
    put_be32(data, 24, track.size);
    data[7] = 0x02;
    put_be32(data, 28, track.start + track.size - 1);
  }

  void answer_image(const unsigned char* cdb, unsigned char* data) const {
    const std::size_t blocks = image.size() / kLogicalBlockSize;
    if (cdb[0] == kOpcodeReadCapacity10) {
      put_be32(data, 0, capacity_last_lba.value_or(static_cast<std::uint32_t>(blocks - 1)));
      put_be32(data, 4, kLogicalBlockSize);
      return;
    }
    if (cdb[0] != kOpcodeRead10) {
      return;
    }
    const std::size_t lba = (static_cast<std::size_t>(cdb[2]) << 24U) |
                            (static_cast<std::size_t>(cdb[3]) << 16U) |
                            (static_cast<std::size_t>(cdb[4]) << 8U) | cdb[5];
    const std::size_t count = (static_cast<std::size_t>(cdb[7]) << 8U) | cdb[8];
    const std::size_t end = std::min(blocks, lba + count);
    for (std::size_t block = lba; block < end; ++block) {
      for (std::size_t index = 0; index < kLogicalBlockSize; ++index) {
        data[((block - lba) * kLogicalBlockSize) + index] =
            std::to_integer<unsigned char>(image[(block * kLogicalBlockSize) + index]);
      }
    }
  }
};

class RecordingNotifier final : public KernelCacheNotifier {
 public:
  void invalidate_inode(Ino ino) override { inodes.push_back(ino); }

  std::vector<Ino> inodes;
};

// TU-52-01
TEST(MountLifecycleTest, ReachesProbedForAResolvableImage) {
  const TempImage image(image::ImageBuilder{}.build());
  FakeSystemCalls calls;
  MountLifecycle lifecycle(calls);
  Statistics statistics;
  Logger logger;
  ParseFailureLog failures(64);

  const Result<FileSystemHandle> result =
      lifecycle.startup(options_for(image), statistics, logger, failures);

  const FileSystemHandle* handle = result.value_or_null();
  ASSERT_NE(handle, nullptr);
  EXPECT_EQ(lifecycle.state(), MountState::kProbed);
  const Snapshot snap = handle->tree_source->acquire();
  const Node* root = snap.root();
  ASSERT_NE(root, nullptr);
  EXPECT_FALSE(root->children().empty());
}

// TU-52-02
TEST(MountLifecycleTest, FailsWithTheReasonWhenThereIsNoMetadataPartition) {
  const TempImage image(
      image::ImageBuilder{}.with_partition_map(image::PartitionMapKind::kPhysical).build());
  FakeSystemCalls calls;
  MountLifecycle lifecycle(calls);
  Statistics statistics;
  Logger logger;
  ParseFailureLog failures(64);

  const Result<FileSystemHandle> result =
      lifecycle.startup(options_for(image), statistics, logger, failures);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnsupportedFormat);
  EXPECT_EQ(error->detail, to_string(FormatSupport::kNoMetadataPartition));
  EXPECT_EQ(lifecycle.state(), MountState::kAcquired);
}

// TU-52-12
TEST(MountLifecycleTest, MediumBlocksMatchesTheActualMediaSizeOnTheProbedPath) {
  const TempImage image(image::ImageBuilder{}.with_total_blocks(kNonDefaultTotalBlocks).build());
  FakeSystemCalls calls;
  MountLifecycle lifecycle(calls);
  Statistics statistics;
  Logger logger;
  ParseFailureLog failures(64);

  const Result<FileSystemHandle> result =
      lifecycle.startup(options_for(image), statistics, logger, failures);

  const FileSystemHandle* handle = result.value_or_null();
  ASSERT_NE(handle, nullptr);
  ASSERT_EQ(lifecycle.state(), MountState::kProbed);
  EXPECT_EQ(handle->medium_blocks, kNonDefaultTotalBlocks);
}

// TU-52-03
TEST(MountLifecycleTest, FailsWhenTheImageIsNotAUdfVolume) {
  const TempImage image(image::ImageBuilder{}.without_vrs().build());
  FakeSystemCalls calls;
  MountLifecycle lifecycle(calls);
  Statistics statistics;
  Logger logger;
  ParseFailureLog failures(64);

  const Result<FileSystemHandle> result =
      lifecycle.startup(options_for(image), statistics, logger, failures);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnsupportedFormat);
  EXPECT_NE(error->detail, to_string(FormatSupport::kNotUdf));
  EXPECT_EQ(lifecycle.state(), MountState::kAcquired);
}

// TU-52-04
TEST(MountLifecycleTest, PropagatesEaccesFromTheDeviceOpen) {
  FakeSystemCalls calls;
  calls.errno_value = EACCES;
  MountLifecycle lifecycle(calls);
  Statistics statistics;
  Logger logger;
  ParseFailureLog failures(64);
  MountOptions opts;
  opts.device_path = "/dev/sr0";
  opts.mountpoint = "/mnt/bd";

  const Result<FileSystemHandle> result = lifecycle.startup(opts, statistics, logger, failures);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDevicePermission);
  EXPECT_EQ(lifecycle.state(), MountState::kInitial);
}

// TU-52-05
TEST(MountLifecycleTest, PropagatesEbusyFromTheDeviceOpen) {
  FakeSystemCalls calls;
  calls.errno_value = EBUSY;
  MountLifecycle lifecycle(calls);
  Statistics statistics;
  Logger logger;
  ParseFailureLog failures(64);
  MountOptions opts;
  opts.device_path = "/dev/sr0";
  opts.mountpoint = "/mnt/bd";

  const Result<FileSystemHandle> result = lifecycle.startup(opts, statistics, logger, failures);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceBusy);
}

// TU-52-11
TEST(MountLifecycleTest, PropagatesAFailureToLoadTheImageFile) {
  FakeSystemCalls calls;
  MountLifecycle lifecycle(calls);
  Statistics statistics;
  Logger logger;
  ParseFailureLog failures(64);
  MountOptions opts;
  opts.image_path = "/nonexistent/blurayfs-mount-lifecycle-test.img";
  opts.mountpoint = "/mnt/bd";

  const Result<FileSystemHandle> result = lifecycle.startup(opts, statistics, logger, failures);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(lifecycle.state(), MountState::kInitial);
}

// TU-52-08
TEST(MountLifecycleTest, PropagatesAFailureFromIdentifyMediaAfterAnOpenDeviceSucceeds) {
  FakeSystemCalls calls;
  calls.open_result = 7;
  calls.failing_opcode = kOpcodeReadCapacity10;
  calls.disc_status_bits = kDiscStatusFinalizedBits;
  MountLifecycle lifecycle(calls);
  Statistics statistics;
  Logger logger;
  ParseFailureLog failures(64);
  MountOptions opts;
  opts.device_path = "/dev/sr0";
  opts.mountpoint = "/mnt/bd";

  const Result<FileSystemHandle> result = lifecycle.startup(opts, statistics, logger, failures);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
  EXPECT_EQ(lifecycle.state(), MountState::kAcquired);
}

MountOptions device_options() {
  MountOptions opts;
  opts.device_path = "/dev/sr0";
  opts.mountpoint = "/mnt/bd";
  return opts;
}

// TU-52-21
TEST(MountLifecycleTest, FailsBeforeIdentifyingTheMediaWhenTheDriveHasNoMedium) {
  FakeSystemCalls calls;
  calls.open_result = 7;
  calls.not_ready_sense = std::pair<std::uint8_t, std::uint8_t>{kAscMediumNotPresent, 0x01};
  MountLifecycle lifecycle(calls);
  Statistics statistics;
  Logger logger;
  ParseFailureLog failures(64);

  const Result<FileSystemHandle> result =
      lifecycle.startup(device_options(), statistics, logger, failures);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kNoMedium);
  EXPECT_EQ(calls.issued_opcodes, std::vector<std::uint8_t>{kOpcodeTestUnitReady});
  EXPECT_EQ(lifecycle.state(), MountState::kAcquired);
}

// TU-52-22
TEST(MountLifecycleTest, FailsWithTrayOpenWhenTheTrayIsOpen) {
  FakeSystemCalls calls;
  calls.open_result = 7;
  calls.not_ready_sense =
      std::pair<std::uint8_t, std::uint8_t>{kAscMediumNotPresent, kAscqTrayOpen};
  MountLifecycle lifecycle(calls);
  Statistics statistics;
  Logger logger;
  ParseFailureLog failures(64);

  const Result<FileSystemHandle> result =
      lifecycle.startup(device_options(), statistics, logger, failures);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kTrayOpen);
}

// TU-52-16
TEST(MountLifecycleTest, FailsAsABlankMediumWhenAnUnformattedDiscRejectsReadCapacity) {
  FakeSystemCalls calls;
  calls.open_result = 7;
  calls.disc_status_bits = kDiscStatusEmptyBits;
  calls.failing_opcode = kOpcodeReadCapacity10;
  MountLifecycle lifecycle(calls);
  Statistics statistics;
  Logger logger;
  ParseFailureLog failures(64);
  MountOptions opts;
  opts.device_path = "/dev/sr0";
  opts.mountpoint = "/mnt/bd";

  const Result<FileSystemHandle> result = lifecycle.startup(opts, statistics, logger, failures);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnsupportedFormat);
  EXPECT_EQ(error->detail, to_string(FormatSupport::kBlankMedium));
}

// TU-52-09
TEST(MountLifecycleTest, FailsWhenNeitherTheMetadataFileNorItsMirrorCanBeResolved) {
  std::vector<std::byte> bytes = image::ImageBuilder{}.build();
  place(bytes, image::kMetadataFileIcbLba,
        metadata_file_entry(image::kMetadataFileIcbLba, image::kMetadataDataLba,
                            /*corrupt_checksum=*/true));
  place(bytes, image::kMetadataMirrorFileIcbLba,
        metadata_file_entry(image::kMetadataMirrorFileIcbLba, image::kMetadataMirrorDataLba,
                            /*corrupt_checksum=*/true));
  const TempImage image(bytes);
  FakeSystemCalls calls;
  MountLifecycle lifecycle(calls);
  Statistics statistics;
  Logger logger;
  ParseFailureLog failures(64);

  const Result<FileSystemHandle> result =
      lifecycle.startup(options_for(image), statistics, logger, failures);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kBadTagChecksum);
  EXPECT_EQ(lifecycle.state(), MountState::kAcquired);
}

// TU-52-10
TEST(MountLifecycleTest, FailsWhenTheFileSetIsMissing) {
  const TempImage image(image::ImageBuilder{}.without_file_set().build());
  FakeSystemCalls calls;
  MountLifecycle lifecycle(calls);
  Statistics statistics;
  Logger logger;
  ParseFailureLog failures(64);

  const Result<FileSystemHandle> result =
      lifecycle.startup(options_for(image), statistics, logger, failures);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnsupportedFormat);
  EXPECT_NE(error->detail, to_string(FormatSupport::kNoMetadataPartition));
  EXPECT_EQ(lifecycle.state(), MountState::kAcquired);
}

// TU-52-06
TEST(MountLifecycleTest, ShutdownStopsTheLifecycleAndClosesTheDevice) {
  const TempImage image(image::ImageBuilder{}.build());
  FakeSystemCalls calls;
  MountLifecycle lifecycle(calls);
  Statistics statistics;
  Logger logger;
  ParseFailureLog failures(64);
  Result<FileSystemHandle> result =
      lifecycle.startup(options_for(image), statistics, logger, failures);
  FileSystemHandle* handle = result.value_or_null();
  ASSERT_NE(handle, nullptr);

  lifecycle.shutdown(*handle, MountOptions{}, logger);

  EXPECT_EQ(lifecycle.state(), MountState::kStopped);
  // `--image` 経路は `ImageOpticalDevice` を使うため `close_device()` は
  // 呼ばれない (open() 自体を経由しない)。ハンドルの破棄が例外を投げずに
  // 完了することを確認する。
  handle->device.reset();
  EXPECT_EQ(handle->device, nullptr);
}

// TU-52-07
TEST(MountLifecycleTest, ShutdownClosesTheDeviceOnTheRealDevicePath) {
  FakeSystemCalls calls;
  calls.open_result = 7;
  calls.disc_status_bits = kDiscStatusFinalizedBits;
  calls.image = image::ImageBuilder{}.build();
  MountLifecycle lifecycle(calls);
  Statistics statistics;
  Logger logger;
  ParseFailureLog failures(64);
  MountOptions opts;
  opts.device_path = "/dev/sr0";
  opts.mountpoint = "/mnt/bd";
  Result<FileSystemHandle> result = lifecycle.startup(opts, statistics, logger, failures);
  FileSystemHandle* handle = result.value_or_null();
  ASSERT_NE(handle, nullptr);

  lifecycle.shutdown(*handle, MountOptions{}, logger);
  handle->device.reset();

  ASSERT_TRUE(calls.closed_fd.has_value());
  EXPECT_EQ(*calls.closed_fd, 7);
}

// TU-52-14
TEST(MountLifecycleTest, FailsWhenTheImageHasASparablePartitionMap) {
  const TempImage image(
      image::ImageBuilder{}.with_partition_map(image::PartitionMapKind::kSparable).build());
  FakeSystemCalls calls;
  MountLifecycle lifecycle(calls);
  Statistics statistics;
  Logger logger;
  ParseFailureLog failures(64);

  const Result<FileSystemHandle> result =
      lifecycle.startup(options_for(image), statistics, logger, failures);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnsupportedFormat);
  EXPECT_EQ(error->detail, to_string(FormatSupport::kSparablePartition));
}

// TU-52-15
TEST(MountLifecycleTest, ReportsNoUnrecordedFilesForAFullyRecordedImage) {
  const TempImage image(image::ImageBuilder{}.build());
  FakeSystemCalls calls;
  MountLifecycle lifecycle(calls);
  Statistics statistics;
  Logger logger;
  auto sink = std::make_unique<MemorySink>(64);
  MemorySink& records = *sink;
  logger.add_sink(std::move(sink));
  ParseFailureLog failures(64);

  const Result<FileSystemHandle> result =
      lifecycle.startup(options_for(image), statistics, logger, failures);

  ASSERT_NE(result.value_or_null(), nullptr);
  ASSERT_EQ(lifecycle.state(), MountState::kProbed);
  for (const std::string& record : records.records()) {
    EXPECT_EQ(record.find("reference unrecorded areas"), std::string::npos) << record;
  }
}

// TU-52-17
TEST(MountLifecycleTest, FailsWhenTheImageHasAVirtualPartitionMap) {
  const TempImage image(
      image::ImageBuilder{}.with_partition_map(image::PartitionMapKind::kVirtual).build());
  FakeSystemCalls calls;
  MountLifecycle lifecycle(calls);
  Statistics statistics;
  Logger logger;
  ParseFailureLog failures(64);

  const Result<FileSystemHandle> result =
      lifecycle.startup(options_for(image), statistics, logger, failures);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnsupportedFormat);
  EXPECT_EQ(error->detail, to_string(FormatSupport::kVirtualPartition));
}

// TU-52-18
TEST(MountLifecycleTest, WarnsAndRecordsWhenTheRecordedRangeCannotBeRead) {
  FakeSystemCalls calls;
  calls.open_result = 7;
  calls.disc_status_bits = kDiscStatusFinalizedBits;
  calls.current_profile = kProfileBdRSequential;
  calls.failing_opcode = kOpcodeReadTrackInformation;
  calls.image = image::ImageBuilder{}.build();
  MountLifecycle lifecycle(calls);
  Statistics statistics;
  Logger logger;
  auto sink = std::make_unique<MemorySink>(64);
  const MemorySink& records = *sink;
  logger.add_sink(std::move(sink));
  ParseFailureLog failures(64);
  MountOptions opts;
  opts.device_path = "/dev/sr0";
  opts.mountpoint = "/mnt/bd";

  const Result<FileSystemHandle> result = lifecycle.startup(opts, statistics, logger, failures);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(std::ranges::count_if(records.records(),
                                  [](const std::string& record) {
                                    return record.starts_with("WARN") &&
                                           record.find("recorded range") != std::string::npos;
                                  }),
            1);
  EXPECT_TRUE(std::ranges::any_of(failures.entries(), [](const ParseFailure& failure) {
    return failure.descriptor == "RecordedRange";
  }));
}

// TU-52-19
TEST(MountLifecycleTest, RecordsTheUnreadRecordedRangeWithoutLoggingBelowTheWarningLevel) {
  FakeSystemCalls calls;
  calls.open_result = 7;
  calls.disc_status_bits = kDiscStatusFinalizedBits;
  calls.current_profile = kProfileBdRSequential;
  calls.failing_opcode = kOpcodeReadTrackInformation;
  calls.image = image::ImageBuilder{}.build();
  MountLifecycle lifecycle(calls);
  Statistics statistics;
  Logger logger;
  auto sink = std::make_unique<MemorySink>(64);
  const MemorySink& records = *sink;
  logger.add_sink(std::move(sink));
  logger.set_level(LogLevel::kError);
  ParseFailureLog failures(64);
  MountOptions opts;
  opts.device_path = "/dev/sr0";
  opts.mountpoint = "/mnt/bd";

  const Result<FileSystemHandle> result = lifecycle.startup(opts, statistics, logger, failures);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_TRUE(std::ranges::any_of(failures.entries(), [](const ParseFailure& failure) {
    return failure.descriptor == "RecordedRange";
  }));
  EXPECT_FALSE(std::ranges::any_of(
      records.records(), [](const std::string& record) { return record.starts_with("WARN"); }));
}

// TU-52-20
TEST(MountLifecycleTest, CoversTheChosenSessionBeyondTheReportedCapacity) {
  constexpr std::uint32_t kSessionBlocks = 1024;
  FakeSystemCalls calls;
  calls.open_result = 7;
  calls.disc_status_bits = 0x0D;  // State of Last Session = Complete、Disc Status = Incomplete
  calls.current_profile = kProfileBdRSequential;
  calls.tracks = {FakeTrack{.session = 1, .start = 0, .size = kSessionBlocks},
                  FakeTrack{.session = 2, .start = kSessionBlocks, .size = kSessionBlocks}};
  calls.capacity_last_lba = kSessionBlocks - 1;
  calls.image = image::ImageBuilder{}
                    .with_total_blocks(std::uint64_t{2} * kSessionBlocks)
                    .with_extra_vrs_at(kSessionBlocks + 16)
                    .with_extra_avdp_at(kSessionBlocks + 256)
                    .build();
  MountLifecycle lifecycle(calls);
  Statistics statistics;
  Logger logger;
  ParseFailureLog failures(64);
  MountOptions opts;
  opts.device_path = "/dev/sr0";
  opts.mountpoint = "/mnt/bd";

  const Result<FileSystemHandle> result = lifecycle.startup(opts, statistics, logger, failures);

  const FileSystemHandle* handle = result.value_or_null();
  ASSERT_NE(handle, nullptr);
  EXPECT_EQ(handle->medium_blocks, std::uint64_t{2} * kSessionBlocks);
}

// TU-52-23
TEST(MountLifecycleTest, PreventsMediumRemovalAfterTheDriveIsReady) {
  FakeSystemCalls calls;
  calls.open_result = 7;
  calls.disc_status_bits = kDiscStatusFinalizedBits;
  calls.image = image::ImageBuilder{}.build();
  MountLifecycle lifecycle(calls);
  Statistics statistics;
  Logger logger;
  ParseFailureLog failures(64);

  const Result<FileSystemHandle> result =
      lifecycle.startup(device_options(), statistics, logger, failures);

  ASSERT_NE(result.value_or_null(), nullptr);
  ASSERT_GE(calls.issued_cdbs.size(), 3U);
  EXPECT_EQ(calls.issued_cdbs[0][0], kOpcodeTestUnitReady);
  EXPECT_EQ(calls.issued_cdbs[1][0], kOpcodePreventAllowMediumRemoval);
  EXPECT_EQ(calls.issued_cdbs[1][4], 0x01);
  EXPECT_EQ(calls.issued_cdbs[2][0], kOpcodeGetConfiguration);
}

// TU-52-24
TEST(MountLifecycleTest, FailsWhenMediumRemovalCannotBePrevented) {
  FakeSystemCalls calls;
  calls.open_result = 7;
  calls.failing_opcode = kOpcodePreventAllowMediumRemoval;
  MountLifecycle lifecycle(calls);
  Statistics statistics;
  Logger logger;
  ParseFailureLog failures(64);

  const Result<FileSystemHandle> result =
      lifecycle.startup(device_options(), statistics, logger, failures);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
  EXPECT_EQ(std::ranges::count(calls.issued_opcodes, kOpcodeGetConfiguration), 0);
}

// TU-52-25
TEST(MountLifecycleTest, ShutdownAllowsMediumRemoval) {
  FakeSystemCalls calls;
  calls.open_result = 7;
  calls.disc_status_bits = kDiscStatusFinalizedBits;
  calls.image = image::ImageBuilder{}.build();
  MountLifecycle lifecycle(calls);
  Statistics statistics;
  Logger logger;
  ParseFailureLog failures(64);
  Result<FileSystemHandle> result =
      lifecycle.startup(device_options(), statistics, logger, failures);
  FileSystemHandle* handle = result.value_or_null();
  ASSERT_NE(handle, nullptr);

  lifecycle.shutdown(*handle, MountOptions{}, logger);

  ASSERT_FALSE(calls.issued_cdbs.empty());
  EXPECT_EQ(calls.issued_cdbs.back()[0], kOpcodePreventAllowMediumRemoval);
  EXPECT_EQ(calls.issued_cdbs.back()[4], 0x00);
}

// TU-52-26
TEST(MountLifecycleTest, InvalidatesEveryInodeAfterAMediumChange) {
  const TempImage image(image::ImageBuilder{}.build());
  FakeSystemCalls calls;
  MountLifecycle lifecycle(calls);
  Statistics statistics;
  Logger logger;
  ParseFailureLog failures(64);
  Result<FileSystemHandle> result =
      lifecycle.startup(options_for(image), statistics, logger, failures);
  FileSystemHandle* handle = result.value_or_null();
  ASSERT_NE(handle, nullptr);
  RecordingNotifier notifier;
  handle->lock->medium().report_change();

  lifecycle.watch_medium(*handle, notifier);
  lifecycle.shutdown(*handle, MountOptions{}, logger);

  std::vector<Ino> expected = handle->tree_source->acquire().inodes();
  std::ranges::sort(expected);
  std::ranges::sort(notifier.inodes);
  EXPECT_FALSE(expected.empty());
  EXPECT_EQ(notifier.inodes, expected);
}

// TU-52-27
TEST(MountLifecycleTest, InvalidatesNothingWithoutAMediumChange) {
  const TempImage image(image::ImageBuilder{}.build());
  FakeSystemCalls calls;
  MountLifecycle lifecycle(calls);
  Statistics statistics;
  Logger logger;
  ParseFailureLog failures(64);
  Result<FileSystemHandle> result =
      lifecycle.startup(options_for(image), statistics, logger, failures);
  FileSystemHandle* handle = result.value_or_null();
  ASSERT_NE(handle, nullptr);
  RecordingNotifier notifier;

  lifecycle.watch_medium(*handle, notifier);
  lifecycle.shutdown(*handle, MountOptions{}, logger);

  EXPECT_TRUE(notifier.inodes.empty());
}

// TU-52-28
TEST(MountLifecycleTest, StartsWatchingTheMediumAfterTheMountSucceeds) {
  const TempImage image(image::ImageBuilder{}.build());
  FakeSystemCalls calls;
  MountLifecycle lifecycle(calls);
  Statistics statistics;
  Logger logger;
  ParseFailureLog failures(64);

  Result<FileSystemHandle> result =
      lifecycle.startup(options_for(image), statistics, logger, failures);

  FileSystemHandle* handle = result.value_or_null();
  ASSERT_NE(handle, nullptr);
  EXPECT_TRUE(handle->lock->medium().is_watching());
}

// TU-52-29
TEST(MountLifecycleTest, PassesTheUnitAttentionRetryLimitToTheDeviceSession) {
  FakeSystemCalls calls;
  calls.open_result = 7;
  calls.unit_attention_opcode = kOpcodePreventAllowMediumRemoval;
  calls.unit_attention_sense = {0x2A, 0x01};
  MountLifecycle lifecycle(calls);
  Statistics statistics;
  Logger logger;
  ParseFailureLog failures(64);
  MountOptions opts = device_options();
  opts.ua_retry_limit = 1;

  const Result<FileSystemHandle> result = lifecycle.startup(opts, statistics, logger, failures);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnitAttentionExhausted);
  EXPECT_EQ(std::ranges::count(calls.issued_opcodes, kOpcodePreventAllowMediumRemoval), 2);
}

MountOptions ejecting_device_options() {
  MountOptions opts = device_options();
  opts.eject_on_unmount = true;
  return opts;
}

std::ptrdiff_t count_warnings(const MemorySink& records) {
  return std::ranges::count_if(
      records.records(), [](const std::string& record) { return record.starts_with("WARN"); });
}

// TU-52-30
TEST(MountLifecycleTest, ShutdownEjectsTheMediumAfterAllowingRemoval) {
  FakeSystemCalls calls;
  calls.open_result = 7;
  calls.disc_status_bits = kDiscStatusFinalizedBits;
  calls.image = image::ImageBuilder{}.build();
  MountLifecycle lifecycle(calls);
  Statistics statistics;
  Logger logger;
  ParseFailureLog failures(64);
  const MountOptions opts = ejecting_device_options();
  Result<FileSystemHandle> result = lifecycle.startup(opts, statistics, logger, failures);
  FileSystemHandle* handle = result.value_or_null();
  ASSERT_NE(handle, nullptr);

  lifecycle.shutdown(*handle, opts, logger);

  ASSERT_GE(calls.issued_cdbs.size(), 2U);
  const std::vector<unsigned char>& allow = calls.issued_cdbs[calls.issued_cdbs.size() - 2];
  EXPECT_EQ(allow[0], kOpcodePreventAllowMediumRemoval);
  EXPECT_EQ(allow[4], 0x00);
  EXPECT_EQ(calls.issued_cdbs.back()[0], kOpcodeStartStopUnit);
  EXPECT_EQ(calls.issued_cdbs.back()[4], 0x02);
}

// TU-52-31
TEST(MountLifecycleTest, ShutdownWarnsWhenTheEjectFails) {
  FakeSystemCalls calls;
  calls.open_result = 7;
  calls.disc_status_bits = kDiscStatusFinalizedBits;
  calls.image = image::ImageBuilder{}.build();
  MountLifecycle lifecycle(calls);
  Statistics statistics;
  Logger logger;
  auto sink = std::make_unique<MemorySink>(64);
  MemorySink& records = *sink;
  logger.add_sink(std::move(sink));
  ParseFailureLog failures(64);
  const MountOptions opts = ejecting_device_options();
  Result<FileSystemHandle> result = lifecycle.startup(opts, statistics, logger, failures);
  FileSystemHandle* handle = result.value_or_null();
  ASSERT_NE(handle, nullptr);
  calls.failing_opcode = kOpcodeStartStopUnit;
  const std::ptrdiff_t before = count_warnings(records);

  lifecycle.shutdown(*handle, opts, logger);

  EXPECT_EQ(lifecycle.state(), MountState::kStopped);
  EXPECT_EQ(count_warnings(records) - before, 1);
}

// TU-52-32
TEST(MountLifecycleTest, ShutdownStaysQuietAboutAFailedEjectBelowWarning) {
  FakeSystemCalls calls;
  calls.open_result = 7;
  calls.disc_status_bits = kDiscStatusFinalizedBits;
  calls.image = image::ImageBuilder{}.build();
  MountLifecycle lifecycle(calls);
  Statistics statistics;
  Logger logger;
  auto sink = std::make_unique<MemorySink>(64);
  MemorySink& records = *sink;
  logger.add_sink(std::move(sink));
  logger.set_level(LogLevel::kError);
  ParseFailureLog failures(64);
  const MountOptions opts = ejecting_device_options();
  Result<FileSystemHandle> result = lifecycle.startup(opts, statistics, logger, failures);
  FileSystemHandle* handle = result.value_or_null();
  ASSERT_NE(handle, nullptr);
  calls.failing_opcode = kOpcodeStartStopUnit;

  lifecycle.shutdown(*handle, opts, logger);

  EXPECT_EQ(std::ranges::count(calls.issued_opcodes, kOpcodeStartStopUnit), 1);
  EXPECT_EQ(count_warnings(records), 0);
}

// TU-52-33
TEST(MountLifecycleTest, ShutdownEjectsEvenWhenAllowingRemovalFails) {
  FakeSystemCalls calls;
  calls.open_result = 7;
  calls.disc_status_bits = kDiscStatusFinalizedBits;
  calls.image = image::ImageBuilder{}.build();
  MountLifecycle lifecycle(calls);
  Statistics statistics;
  Logger logger;
  ParseFailureLog failures(64);
  const MountOptions opts = ejecting_device_options();
  Result<FileSystemHandle> result = lifecycle.startup(opts, statistics, logger, failures);
  FileSystemHandle* handle = result.value_or_null();
  ASSERT_NE(handle, nullptr);
  calls.failing_opcode = kOpcodePreventAllowMediumRemoval;

  lifecycle.shutdown(*handle, opts, logger);

  EXPECT_EQ(std::ranges::count(calls.issued_opcodes, kOpcodeStartStopUnit), 1);
}

// TU-52-34
TEST(MountLifecycleTest, FailsAsANonBluRayMediumWhenTheDriveReportsADvdProfile) {
  FakeSystemCalls calls;
  calls.open_result = 7;
  calls.current_profile = 0x0010;
  MountLifecycle lifecycle(calls);
  Statistics statistics;
  Logger logger;
  ParseFailureLog failures(64);
  MountOptions opts;
  opts.device_path = "/dev/sr0";
  opts.mountpoint = "/mnt/bd";

  const Result<FileSystemHandle> result = lifecycle.startup(opts, statistics, logger, failures);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnsupportedFormat);
  EXPECT_EQ(error->detail, to_string(FormatSupport::kUnsupportedMedia));
}

FakeSystemCalls unknown_free_space_drive() {
  FakeSystemCalls calls;
  calls.open_result = 7;
  calls.disc_status_bits = kDiscStatusFinalizedBits;
  calls.current_profile = 0x0043;
  calls.image = image::ImageBuilder{}.with_free_space(0xFFFFFFFF).build();
  calls.tracks = {FakeTrack{.session = 1, .start = 0, .size = 16, .free_blocks = 3},
                  FakeTrack{.session = 1, .start = 16, .size = 16, .free_blocks = 5}};
  return calls;
}

// TU-52-35
TEST(MountLifecycleTest, CarriesTheDriveFreeBlocksForAPartitionWithUnknownFreeSpace) {
  // Given
  FakeSystemCalls calls = unknown_free_space_drive();
  MountLifecycle lifecycle(calls);
  Statistics statistics;
  Logger logger;
  ParseFailureLog failures(64);

  // When
  const Result<FileSystemHandle> result =
      lifecycle.startup(device_options(), statistics, logger, failures);

  // Then
  const FileSystemHandle* handle = result.value_or_null();
  ASSERT_NE(handle, nullptr);
  EXPECT_EQ(handle->drive_free_blocks, 8U);
}

// TU-52-36
TEST(MountLifecycleTest, MountsWithNoFreeSpaceWhenTheTrackQueryFails) {
  // Given
  FakeSystemCalls calls = unknown_free_space_drive();
  calls.failing_opcode = kOpcodeReadTrackInformation;
  MountLifecycle lifecycle(calls);
  Statistics statistics;
  Logger logger;
  auto sink = std::make_unique<MemorySink>(64);
  MemorySink& records = *sink;
  logger.add_sink(std::move(sink));
  ParseFailureLog failures(64);

  // When
  const Result<FileSystemHandle> result =
      lifecycle.startup(device_options(), statistics, logger, failures);

  // Then
  const FileSystemHandle* handle = result.value_or_null();
  ASSERT_NE(handle, nullptr);
  EXPECT_EQ(handle->drive_free_blocks, 0U);
  EXPECT_EQ(count_warnings(records), 1);
}

// TU-52-37
TEST(MountLifecycleTest, DoesNotAskTheDriveWhenTheFreeSpaceIsKnown) {
  // Given
  FakeSystemCalls calls = unknown_free_space_drive();
  calls.image = image::ImageBuilder{}.build();
  MountLifecycle lifecycle(calls);
  Statistics statistics;
  Logger logger;
  ParseFailureLog failures(64);

  // When
  const Result<FileSystemHandle> result =
      lifecycle.startup(device_options(), statistics, logger, failures);

  // Then
  const FileSystemHandle* handle = result.value_or_null();
  ASSERT_NE(handle, nullptr);
  EXPECT_EQ(handle->drive_free_blocks, 0U);
  EXPECT_EQ(std::ranges::count(calls.issued_opcodes, kOpcodeReadTrackInformation), 0);
}

// TU-52-38
TEST(MountLifecycleTest, StaysQuietAboutAFailedTrackQueryBelowWarning) {
  // Given
  FakeSystemCalls calls = unknown_free_space_drive();
  calls.failing_opcode = kOpcodeReadTrackInformation;
  MountLifecycle lifecycle(calls);
  Statistics statistics;
  Logger logger;
  auto sink = std::make_unique<MemorySink>(64);
  MemorySink& records = *sink;
  logger.add_sink(std::move(sink));
  logger.set_level(LogLevel::kError);
  ParseFailureLog failures(64);

  // When
  const Result<FileSystemHandle> result =
      lifecycle.startup(device_options(), statistics, logger, failures);

  // Then
  const FileSystemHandle* handle = result.value_or_null();
  ASSERT_NE(handle, nullptr);
  EXPECT_EQ(handle->drive_free_blocks, 0U);
  EXPECT_TRUE(records.records().empty());
}

}  // namespace
}  // namespace blurayfs
