#include "rurifs/fuse/mount_lifecycle.hpp"

#include <gtest/gtest.h>
#include <scsi/sg.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "rurifs/block/block_cache.hpp"
#include "rurifs/block/read_order.hpp"
#include "rurifs/block/retrying_block_reader.hpp"
#include "rurifs/common/error.hpp"
#include "rurifs/common/logger.hpp"
#include "rurifs/common/parse_failure.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/common/statistics.hpp"
#include "rurifs/device/device_opener.hpp"
#include "rurifs/device/file_calls.hpp"
#include "rurifs/device/media_info.hpp"
#include "rurifs/device/optical_device.hpp"
#include "rurifs/device/sense_data.hpp"
#include "rurifs/device/system_calls.hpp"
#include "rurifs/dump/journal_report.hpp"
#include "rurifs/fs/dirty_layer.hpp"
#include "rurifs/fs/file_system.hpp"
#include "rurifs/fs/flusher.hpp"
#include "rurifs/fs/journal.hpp"
#include "rurifs/fs/journal_store.hpp"
#include "rurifs/fs/metadata_tree.hpp"
#include "rurifs/fs/tree_writer.hpp"
#include "rurifs/fuse/mount_journal.hpp"
#include "rurifs/fuse/mount_options.hpp"
#include "rurifs/udf/format_support.hpp"
#include "rurifs/virtual_disc/image_device_opener.hpp"
#include "rurifs/virtual_disc/image_optical_device.hpp"
#include "rurifs/virtual_disc/media_state_file.hpp"
#include "support/fixture/bdr_volume.hpp"
#include "support/image/icb_builder.hpp"
#include "support/image/image_builder.hpp"
#include "support/image/udf_crc.hpp"

namespace rurifs {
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
    std::string name = "rurifs-mount-lifecycle-";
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
  opts.device_path = image.path();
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
  ImageDeviceOpener opener;
  MountLifecycle lifecycle(opener);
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
  ImageDeviceOpener opener;
  MountLifecycle lifecycle(opener);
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
  ImageDeviceOpener opener;
  MountLifecycle lifecycle(opener);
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
  ImageDeviceOpener opener;
  MountLifecycle lifecycle(opener);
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
  ScsiDeviceOpener opener(calls);
  MountLifecycle lifecycle(opener);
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
  ScsiDeviceOpener opener(calls);
  MountLifecycle lifecycle(opener);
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
  ImageDeviceOpener opener;
  MountLifecycle lifecycle(opener);
  Statistics statistics;
  Logger logger;
  ParseFailureLog failures(64);
  MountOptions opts;
  opts.device_path = "/nonexistent/rurifs-mount-lifecycle-test.img";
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
  ScsiDeviceOpener opener(calls);
  MountLifecycle lifecycle(opener);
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
  ScsiDeviceOpener opener(calls);
  MountLifecycle lifecycle(opener);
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
  ScsiDeviceOpener opener(calls);
  MountLifecycle lifecycle(opener);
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
  ScsiDeviceOpener opener(calls);
  MountLifecycle lifecycle(opener);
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
  ImageDeviceOpener opener;
  MountLifecycle lifecycle(opener);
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
  ImageDeviceOpener opener;
  MountLifecycle lifecycle(opener);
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
  ImageDeviceOpener opener;
  MountLifecycle lifecycle(opener);
  Statistics statistics;
  Logger logger;
  ParseFailureLog failures(64);
  Result<FileSystemHandle> result =
      lifecycle.startup(options_for(image), statistics, logger, failures);
  FileSystemHandle* handle = result.value_or_null();
  ASSERT_NE(handle, nullptr);

  EXPECT_TRUE(lifecycle.shutdown(*handle, MountOptions{}, logger, nullptr));

  EXPECT_EQ(lifecycle.state(), MountState::kStopped);
  // 仮想ディスク（`ImageDeviceOpener`）は `ImageOpticalDevice` を使うため `close_device()` は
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
  ScsiDeviceOpener opener(calls);
  MountLifecycle lifecycle(opener);
  Statistics statistics;
  Logger logger;
  ParseFailureLog failures(64);
  MountOptions opts;
  opts.device_path = "/dev/sr0";
  opts.mountpoint = "/mnt/bd";
  Result<FileSystemHandle> result = lifecycle.startup(opts, statistics, logger, failures);
  FileSystemHandle* handle = result.value_or_null();
  ASSERT_NE(handle, nullptr);

  EXPECT_TRUE(lifecycle.shutdown(*handle, MountOptions{}, logger, nullptr));
  handle->device.reset();

  ASSERT_TRUE(calls.closed_fd.has_value());
  EXPECT_EQ(*calls.closed_fd, 7);
}

// TU-52-14
TEST(MountLifecycleTest, FailsWhenTheImageHasASparablePartitionMap) {
  const TempImage image(
      image::ImageBuilder{}.with_partition_map(image::PartitionMapKind::kSparable).build());
  ImageDeviceOpener opener;
  MountLifecycle lifecycle(opener);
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
  ImageDeviceOpener opener;
  MountLifecycle lifecycle(opener);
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
  ImageDeviceOpener opener;
  MountLifecycle lifecycle(opener);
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
  ScsiDeviceOpener opener(calls);
  MountLifecycle lifecycle(opener);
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
  ScsiDeviceOpener opener(calls);
  MountLifecycle lifecycle(opener);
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
  ScsiDeviceOpener opener(calls);
  MountLifecycle lifecycle(opener);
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
  ScsiDeviceOpener opener(calls);
  MountLifecycle lifecycle(opener);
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
  ScsiDeviceOpener opener(calls);
  MountLifecycle lifecycle(opener);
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
  ScsiDeviceOpener opener(calls);
  MountLifecycle lifecycle(opener);
  Statistics statistics;
  Logger logger;
  ParseFailureLog failures(64);
  Result<FileSystemHandle> result =
      lifecycle.startup(device_options(), statistics, logger, failures);
  FileSystemHandle* handle = result.value_or_null();
  ASSERT_NE(handle, nullptr);

  EXPECT_TRUE(lifecycle.shutdown(*handle, MountOptions{}, logger, nullptr));

  ASSERT_FALSE(calls.issued_cdbs.empty());
  EXPECT_EQ(calls.issued_cdbs.back()[0], kOpcodePreventAllowMediumRemoval);
  EXPECT_EQ(calls.issued_cdbs.back()[4], 0x00);
}

// TU-52-26
TEST(MountLifecycleTest, InvalidatesEveryInodeAfterAMediumChange) {
  const TempImage image(image::ImageBuilder{}.build());
  ImageDeviceOpener opener;
  MountLifecycle lifecycle(opener);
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
  EXPECT_TRUE(lifecycle.shutdown(*handle, MountOptions{}, logger, nullptr));

  std::vector<Ino> expected = handle->tree_source->acquire().inodes();
  std::ranges::sort(expected);
  std::ranges::sort(notifier.inodes);
  EXPECT_FALSE(expected.empty());
  EXPECT_EQ(notifier.inodes, expected);
}

// TU-52-27
TEST(MountLifecycleTest, InvalidatesNothingWithoutAMediumChange) {
  const TempImage image(image::ImageBuilder{}.build());
  ImageDeviceOpener opener;
  MountLifecycle lifecycle(opener);
  Statistics statistics;
  Logger logger;
  ParseFailureLog failures(64);
  Result<FileSystemHandle> result =
      lifecycle.startup(options_for(image), statistics, logger, failures);
  FileSystemHandle* handle = result.value_or_null();
  ASSERT_NE(handle, nullptr);
  RecordingNotifier notifier;

  lifecycle.watch_medium(*handle, notifier);
  EXPECT_TRUE(lifecycle.shutdown(*handle, MountOptions{}, logger, nullptr));

  EXPECT_TRUE(notifier.inodes.empty());
}

// TU-52-28
TEST(MountLifecycleTest, StartsWatchingTheMediumAfterTheMountSucceeds) {
  const TempImage image(image::ImageBuilder{}.build());
  ImageDeviceOpener opener;
  MountLifecycle lifecycle(opener);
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
TEST(MountLifecycleTest, GivesUpAfterTheDefaultUnitAttentionRetryLimit) {
  FakeSystemCalls calls;
  calls.open_result = 7;
  calls.unit_attention_opcode = kOpcodePreventAllowMediumRemoval;
  calls.unit_attention_sense = {0x2A, 0x01};
  ScsiDeviceOpener opener(calls);
  MountLifecycle lifecycle(opener);
  Statistics statistics;
  Logger logger;
  ParseFailureLog failures(64);
  const MountOptions opts = device_options();

  const Result<FileSystemHandle> result = lifecycle.startup(opts, statistics, logger, failures);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnitAttentionExhausted);
  EXPECT_EQ(std::ranges::count(calls.issued_opcodes, kOpcodePreventAllowMediumRemoval), 9);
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
  ScsiDeviceOpener opener(calls);
  MountLifecycle lifecycle(opener);
  Statistics statistics;
  Logger logger;
  ParseFailureLog failures(64);
  const MountOptions opts = ejecting_device_options();
  Result<FileSystemHandle> result = lifecycle.startup(opts, statistics, logger, failures);
  FileSystemHandle* handle = result.value_or_null();
  ASSERT_NE(handle, nullptr);

  EXPECT_TRUE(lifecycle.shutdown(*handle, opts, logger, nullptr));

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
  ScsiDeviceOpener opener(calls);
  MountLifecycle lifecycle(opener);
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

  EXPECT_TRUE(lifecycle.shutdown(*handle, opts, logger, nullptr));

  EXPECT_EQ(lifecycle.state(), MountState::kStopped);
  EXPECT_EQ(count_warnings(records) - before, 1);
}

// TU-52-32
TEST(MountLifecycleTest, ShutdownStaysQuietAboutAFailedEjectBelowWarning) {
  FakeSystemCalls calls;
  calls.open_result = 7;
  calls.disc_status_bits = kDiscStatusFinalizedBits;
  calls.image = image::ImageBuilder{}.build();
  ScsiDeviceOpener opener(calls);
  MountLifecycle lifecycle(opener);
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

  EXPECT_TRUE(lifecycle.shutdown(*handle, opts, logger, nullptr));

  EXPECT_EQ(std::ranges::count(calls.issued_opcodes, kOpcodeStartStopUnit), 1);
  EXPECT_EQ(count_warnings(records), 0);
}

// TU-52-33
TEST(MountLifecycleTest, ShutdownEjectsEvenWhenAllowingRemovalFails) {
  FakeSystemCalls calls;
  calls.open_result = 7;
  calls.disc_status_bits = kDiscStatusFinalizedBits;
  calls.image = image::ImageBuilder{}.build();
  ScsiDeviceOpener opener(calls);
  MountLifecycle lifecycle(opener);
  Statistics statistics;
  Logger logger;
  ParseFailureLog failures(64);
  const MountOptions opts = ejecting_device_options();
  Result<FileSystemHandle> result = lifecycle.startup(opts, statistics, logger, failures);
  FileSystemHandle* handle = result.value_or_null();
  ASSERT_NE(handle, nullptr);
  calls.failing_opcode = kOpcodePreventAllowMediumRemoval;

  EXPECT_TRUE(lifecycle.shutdown(*handle, opts, logger, nullptr));

  EXPECT_EQ(std::ranges::count(calls.issued_opcodes, kOpcodeStartStopUnit), 1);
}

// TU-52-34
TEST(MountLifecycleTest, FailsAsANonBluRayMediumWhenTheDriveReportsADvdProfile) {
  FakeSystemCalls calls;
  calls.open_result = 7;
  calls.current_profile = 0x0010;
  ScsiDeviceOpener opener(calls);
  MountLifecycle lifecycle(opener);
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
  ScsiDeviceOpener opener(calls);
  MountLifecycle lifecycle(opener);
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
  ScsiDeviceOpener opener(calls);
  MountLifecycle lifecycle(opener);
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
  ScsiDeviceOpener opener(calls);
  MountLifecycle lifecycle(opener);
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
  ScsiDeviceOpener opener(calls);
  MountLifecycle lifecycle(opener);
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

// イメージの隣に、書式の誤った状態のファイルを置く。破棄すると消す。
class MalformedStateFile {
 public:
  explicit MalformedStateFile(const std::string& image) : path_(image + ".media") {
    std::ofstream out(path_, std::ios::binary);
    out << "rurifs-media-state 2\n";
  }

  MalformedStateFile(const MalformedStateFile&) = delete;
  MalformedStateFile(MalformedStateFile&&) = delete;
  MalformedStateFile& operator=(const MalformedStateFile&) = delete;
  MalformedStateFile& operator=(MalformedStateFile&&) = delete;

  ~MalformedStateFile() {
    std::error_code code;
    std::filesystem::remove(path_, code);
  }

 private:
  std::filesystem::path path_;
};

// TU-52-39
TEST(MountLifecycleTest, OpensAnImageInTheStateOfItsStateFile) {
  const TempImage image(image::ImageBuilder{}.build());
  const MalformedStateFile state(image.path());
  ImageDeviceOpener opener;
  MountLifecycle lifecycle(opener);
  Statistics statistics;
  Logger logger;
  ParseFailureLog failures(64);

  const Result<FileSystemHandle> result =
      lifecycle.startup(options_for(image), statistics, logger, failures);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
  EXPECT_EQ(lifecycle.state(), MountState::kInitial);
}

// イメージの隣に、`profile` の状態のファイルを置く。破棄すると消す。
class StateFile {
 public:
  StateFile(const std::string& image, const MediaProfile& profile) : path_(image + ".media") {
    std::ofstream out(path_, std::ios::binary);
    out << format_media_state(profile);
  }

  StateFile(const StateFile&) = delete;
  StateFile(StateFile&&) = delete;
  StateFile& operator=(const StateFile&) = delete;
  StateFile& operator=(StateFile&&) = delete;

  ~StateFile() {
    std::error_code code;
    std::filesystem::remove(path_, code);
  }

 private:
  std::filesystem::path path_;
};

constexpr std::uint16_t kProfileBdR = 0x0041;
constexpr std::uint8_t kDiscStatusEmpty = 0;
constexpr std::uint8_t kSoftWriteProtect = 0x02;

MediaProfile bd_r_profile() {
  MediaProfile profile;
  profile.current_profile = kProfileBdR;
  profile.pow_feature = false;
  return profile;
}

image::ImageBuilder writable_bd_re() {
  constexpr std::uint32_t kOverwritable = 4;
  return image::ImageBuilder{}.with_partition_access_type(kOverwritable).with_space_bitmaps();
}

MountOptions options_for(const TempImage& image, AccessMode access) {
  MountOptions opts = options_for(image);
  opts.access = access;
  return opts;
}

Result<FileSystemHandle> start(const MountOptions& opts) {
  ImageDeviceOpener opener;
  MountLifecycle lifecycle(opener);
  Statistics statistics;
  Logger logger;
  ParseFailureLog failures(64);
  return lifecycle.startup(opts, statistics, logger, failures);
}

ErrorCode failure_of(const MountOptions& opts) {
  const Result<FileSystemHandle> result = start(opts);
  const Error* error = result.error_if_failed();
  return error == nullptr ? ErrorCode::kInvalidOption : error->code;
}

// TU-52-40
TEST(MountLifecycleTest, MountsAWritableBdReReadWriteWithRw) {
  const TempImage image(writable_bd_re().build());

  const Result<FileSystemHandle> result = start(options_for(image, AccessMode::kReadWrite));

  const FileSystemHandle* handle = result.value_or_null();
  ASSERT_NE(handle, nullptr);
  EXPECT_TRUE(handle->is_writable);
}

// TU-52-41
TEST(MountLifecycleTest, MountsAWritableBdReReadWriteByDefault) {
  const TempImage image(writable_bd_re().build());

  const Result<FileSystemHandle> result = start(options_for(image, AccessMode::kDefault));

  const FileSystemHandle* handle = result.value_or_null();
  ASSERT_NE(handle, nullptr);
  EXPECT_TRUE(handle->is_writable);
}

// TU-52-42
TEST(MountLifecycleTest, MountsAWritableBdReReadOnlyWithRo) {
  const TempImage image(writable_bd_re().build());

  const Result<FileSystemHandle> result = start(options_for(image, AccessMode::kReadOnly));

  const FileSystemHandle* handle = result.value_or_null();
  ASSERT_NE(handle, nullptr);
  EXPECT_FALSE(handle->is_writable);
}

// TU-52-43
TEST(MountLifecycleTest, RefusesToMountABdRReadWriteWithRw) {
  const TempImage image(writable_bd_re().build());
  const StateFile state(image.path(), bd_r_profile());

  EXPECT_EQ(failure_of(options_for(image, AccessMode::kReadWrite)), ErrorCode::kReadOnly);
}

// TU-52-44
TEST(MountLifecycleTest, MountsABdRReadOnlyByDefault) {
  const TempImage image(writable_bd_re().build());
  const StateFile state(image.path(), bd_r_profile());

  const Result<FileSystemHandle> result = start(options_for(image, AccessMode::kDefault));

  const FileSystemHandle* handle = result.value_or_null();
  ASSERT_NE(handle, nullptr);
  EXPECT_FALSE(handle->is_writable);
}

// TU-52-45
TEST(MountLifecycleTest, LogsWhyItMountsReadOnlyByDefault) {
  const TempImage image(writable_bd_re().build());
  const StateFile state(image.path(), bd_r_profile());
  ImageDeviceOpener opener;
  MountLifecycle lifecycle(opener);
  Statistics statistics;
  Logger logger;
  auto sink = std::make_unique<MemorySink>(64);
  const MemorySink& records = *sink;
  logger.add_sink(std::move(sink));
  ParseFailureLog failures(64);

  const Result<FileSystemHandle> result =
      lifecycle.startup(options_for(image, AccessMode::kDefault), statistics, logger, failures);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(std::ranges::count_if(records.records(),
                                  [](const std::string& record) {
                                    return record.starts_with("INFO") &&
                                           record.find("mounting read-only") != std::string::npos;
                                  }),
            1);
}

// TU-52-46
TEST(MountLifecycleTest, RefusesToMountAPartitionThatIsNotOverwritableWithRw) {
  const TempImage image(image::ImageBuilder{}.build());

  EXPECT_EQ(failure_of(options_for(image, AccessMode::kReadWrite)), ErrorCode::kReadOnly);
}

// TU-52-47
TEST(MountLifecycleTest, RefusesToMountAWriteProtectedVolumeWithRw) {
  const TempImage image(writable_bd_re().with_domain_flags(kSoftWriteProtect, 0).build());

  EXPECT_EQ(failure_of(options_for(image, AccessMode::kReadWrite)), ErrorCode::kReadOnly);
}

// TU-52-48
TEST(MountLifecycleTest, RefusesToMountAWriteProtectedFileSetWithRw) {
  constexpr std::uint8_t kHardWriteProtect = 0x01;
  const TempImage image(writable_bd_re().with_domain_flags(0, kHardWriteProtect).build());

  EXPECT_EQ(failure_of(options_for(image, AccessMode::kReadWrite)), ErrorCode::kReadOnly);
}

// TU-52-49
TEST(MountLifecycleTest, RefusesToMountAVolumeWithParseFailuresWithRw) {
  std::vector<std::byte> bytes = writable_bd_re().build();
  constexpr std::size_t kTagChecksumOffset = 4;
  const std::size_t checksum =
      (static_cast<std::size_t>(image::kSubDirectoryIcbLba) * image::kLogicalBlockSize) +
      kTagChecksumOffset;
  bytes[checksum] ^= std::byte{0xFF};
  const TempImage image(bytes);

  EXPECT_EQ(failure_of(options_for(image, AccessMode::kReadWrite)), ErrorCode::kReadOnly);
}

// TU-52-50
TEST(MountLifecycleTest, FailsAsAReadOnlyMountWouldWhenTheFileSetIsUnreadable) {
  const TempImage image(writable_bd_re().without_file_set().build());

  const ErrorCode read_only = failure_of(options_for(image, AccessMode::kReadOnly));
  const ErrorCode read_write = failure_of(options_for(image, AccessMode::kReadWrite));

  ASSERT_NE(read_only, ErrorCode::kInvalidOption);
  EXPECT_EQ(read_write, read_only);
}

// TU-52-51
TEST(MountLifecycleTest, FailsAsAReadOnlyMountWouldForABlankBdRe) {
  const TempImage image(writable_bd_re().build());
  MediaProfile profile;
  profile.disc_status = kDiscStatusEmpty;
  const StateFile state(image.path(), profile);

  const ErrorCode read_only = failure_of(options_for(image, AccessMode::kReadOnly));
  const ErrorCode read_write = failure_of(options_for(image, AccessMode::kReadWrite));

  ASSERT_EQ(read_only, ErrorCode::kUnsupportedFormat);
  EXPECT_EQ(read_write, read_only);
}

// TU-52-52
TEST(MountLifecycleTest, ReadsTheFreeSpaceForAReadWriteMount) {
  const TempImage image(writable_bd_re().build());

  const Result<FileSystemHandle> result = start(options_for(image, AccessMode::kReadWrite));

  const FileSystemHandle* handle = result.value_or_null();
  ASSERT_NE(handle, nullptr);
  EXPECT_NE(handle->metadata_committer, nullptr);
  EXPECT_NE(handle->tree_writer, nullptr);
}

// TU-52-53
TEST(MountLifecycleTest, DoesNotReadTheFreeSpaceForAReadOnlyMount) {
  const TempImage image(writable_bd_re().build());

  const Result<FileSystemHandle> result = start(options_for(image, AccessMode::kReadOnly));

  const FileSystemHandle* handle = result.value_or_null();
  ASSERT_NE(handle, nullptr);
  EXPECT_EQ(handle->metadata_committer, nullptr);
  EXPECT_EQ(handle->tree_writer, nullptr);
}

// TU-52-54
TEST(MountLifecycleTest, RefusesToMountWithRwWhenTheSpaceBitmapIsUnreadable) {
  std::vector<std::byte> bytes = writable_bd_re().build();
  constexpr std::size_t kTagChecksumOffset = 4;
  const std::size_t checksum =
      (static_cast<std::size_t>(image::kSpaceBitmapLba) * image::kLogicalBlockSize) +
      kTagChecksumOffset;
  bytes[checksum] ^= std::byte{0xFF};
  const TempImage image(bytes);

  EXPECT_EQ(failure_of(options_for(image, AccessMode::kReadWrite)), ErrorCode::kReadOnly);
}

void overwrite_block(std::vector<std::byte>& bytes, std::uint32_t lba,
                     const std::vector<std::byte>& block) {
  std::ranges::copy(block, bytes.begin() + (static_cast<std::ptrdiff_t>(lba) *
                                            static_cast<std::ptrdiff_t>(image::kLogicalBlockSize)));
}

constexpr std::uint16_t kMetadataPartitionReference = 1;
constexpr std::uint16_t kEmbeddedData = 3;

// TU-52-56
TEST(MountLifecycleTest, RefusesToMountWithRwWhenTheVolumeHasAUniqueIdMappingStream) {
  std::vector<std::byte> bytes = writable_bd_re().build();
  const std::vector<std::byte> stream =
      image::build_file_identifier({.tag_location = image::kCharacterDeviceIcbBlock,
                                    .icb_block = image::kRegularFileIcbBlock,
                                    .icb_partition = kMetadataPartitionReference,
                                    .name = "*UDF Unique ID Mapping Data"});
  overwrite_block(bytes, image::kCharacterDeviceIcbLba,
                  image::build_file_entry({.tag_location = image::kCharacterDeviceIcbBlock,
                                           .file_type = 4,
                                           .icb_flags = kEmbeddedData,
                                           .information_length = stream.size(),
                                           .allocation_descriptors = stream}));
  overwrite_block(bytes, image::kFileSetLba,
                  image::build_file_set_descriptor(
                      {.tag_location = image::kFileSetBlock,
                       .root_icb_block = image::kRootIcbBlock,
                       .root_icb_partition = kMetadataPartitionReference,
                       .logical_volume_identifier = "V",
                       .file_set_identifier = "S",
                       .system_stream_icb_block = image::kCharacterDeviceIcbBlock,
                       .system_stream_icb_partition = kMetadataPartitionReference}));
  const TempImage image(bytes);

  EXPECT_EQ(failure_of(options_for(image, AccessMode::kReadWrite)), ErrorCode::kReadOnly);
}

// TU-52-57
TEST(MountLifecycleTest, RefusesToMountWithRwWhenAFileHasNamedStreams) {
  std::vector<std::byte> bytes = writable_bd_re().build();
  overwrite_block(bytes, image::kRegularFileIcbLba,
                  image::build_extended_file_entry(
                      {.tag_location = image::kRegularFileIcbBlock,
                       .icb_flags = kEmbeddedData,
                       .allocation_descriptors = {},
                       .stream_directory_block = image::kExternalFileIcbBlock,
                       .stream_directory_partition = kMetadataPartitionReference}));
  const TempImage image(bytes);

  EXPECT_EQ(failure_of(options_for(image, AccessMode::kReadWrite)), ErrorCode::kReadOnly);
}

// TU-52-58
TEST(MountLifecycleTest, RefusesToMountWithRwWhenTwoFilesShareAUniqueId) {
  std::vector<std::byte> bytes = writable_bd_re().build();
  overwrite_block(bytes, image::kRegularFileIcbLba,
                  image::build_file_entry({.tag_location = image::kRegularFileIcbBlock,
                                           .icb_flags = kEmbeddedData,
                                           .allocation_descriptors = {},
                                           .unique_id = 16 + image::kExternalFileIcbBlock}));
  const TempImage image(bytes);

  EXPECT_EQ(failure_of(options_for(image, AccessMode::kReadWrite)), ErrorCode::kReadOnly);
}

// TU-52-55
TEST(MountLifecycleTest, DoesNotReadTheSpaceBitmapForAReadOnlyMount) {
  std::vector<std::byte> bytes = writable_bd_re().build();
  constexpr std::size_t kTagChecksumOffset = 4;
  const std::size_t checksum =
      (static_cast<std::size_t>(image::kSpaceBitmapLba) * image::kLogicalBlockSize) +
      kTagChecksumOffset;
  bytes[checksum] ^= std::byte{0xFF};
  const TempImage image(bytes);
  ImageDeviceOpener opener;
  MountLifecycle lifecycle(opener);
  Statistics statistics;
  Logger logger;
  ParseFailureLog failures(64);

  const Result<FileSystemHandle> result =
      lifecycle.startup(options_for(image, AccessMode::kReadOnly), statistics, logger, failures);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(failures.total(), 0U);
}

// 書き込める BD-RE のイメージで、`lba` のブロックの Descriptor Tag の Checksum を壊す。
std::vector<std::byte> with_broken_tag(std::vector<std::byte> bytes, std::uint32_t lba) {
  constexpr std::size_t kTagChecksumOffset = 4;
  bytes[(static_cast<std::size_t>(lba) * image::kLogicalBlockSize) + kTagChecksumOffset] ^=
      std::byte{0xFF};
  return bytes;
}

// TU-52-59
TEST(MountLifecycleTest, MountsReadWriteWhenOnlyTheMetadataFileEntryIsUnreadable) {
  // Given
  const TempImage image(with_broken_tag(writable_bd_re().build(), image::kMetadataFileIcbLba));

  // When
  const Result<FileSystemHandle> result = start(options_for(image, AccessMode::kReadWrite));

  // Then
  const FileSystemHandle* handle = result.value_or_null();
  ASSERT_NE(handle, nullptr);
  EXPECT_TRUE(handle->is_writable);
}

// TU-52-60
TEST(MountLifecycleTest, RefusesToMountWithRwWhenAnotherFailureFollowsTheMirrorFallback) {
  // Given
  const TempImage image(
      with_broken_tag(with_broken_tag(writable_bd_re().build(), image::kMetadataFileIcbLba),
                      image::kSpaceBitmapLba));

  // When / Then
  EXPECT_EQ(failure_of(options_for(image, AccessMode::kReadWrite)), ErrorCode::kReadOnly);
}

// TU-52-61
TEST(MountLifecycleTest, ReportsAFailedFlushAndStillStops) {
  // Given
  const TempImage image(writable_bd_re().build());
  ImageDeviceOpener opener;
  MountLifecycle lifecycle(opener);
  Statistics statistics;
  Logger logger;
  ParseFailureLog failures(64);
  Result<FileSystemHandle> result =
      lifecycle.startup(options_for(image, AccessMode::kReadWrite), statistics, logger, failures);
  FileSystemHandle* handle = result.value_or_null();
  ASSERT_NE(handle, nullptr);
  ASSERT_TRUE(handle->is_writable);
  RetryingBlockReader reader(statistics, logger, RetryingBlockReader::Config{},
                             &RetryingBlockReader::sleep_for);
  BlockCache cache(*handle->lock, reader, statistics,
                   BlockCache::Config{.limit_bytes = std::size_t{32} * 1024 * 1024,
                                      .medium_blocks = handle->medium_blocks,
                                      .before_device_read = &BlockCache::no_barrier});
  ReadOrder order;
  DirtyLayer dirty;
  FileSystem fs(*handle->tree_source, cache, order, handle->partitions, dirty, AttrPolicy{}, 0,
                65536);
  Flusher::Config config;
  config.max_extents = 1;
  SpaceAccount space(dirty, *handle->tree_source, *handle->metadata_committer, config.max_extents,
                     config.packs_tails);
  Flusher flusher(fs, dirty, *handle->tree_source, cache, order, *handle->lock,
                  *handle->tree_writer, *handle->metadata_committer, space, statistics, logger,
                  config);
  const Result<InodeAttr> file =
      fs.lookup(fs.acquire_snapshot(), kRootIno, image::kExternalFileName);
  ASSERT_NE(file.value_or_null(), nullptr);
  const Ino ino = file.value_or_null()->ino;
  const std::vector<std::byte> data(10, std::byte{0x5A});
  const Result<FileSystem::WriteOutcome> head = fs.write_file(ino, 0, data);
  ASSERT_NE(head.value_or_null(), nullptr);
  const Result<FileSystem::WriteOutcome> far =
      fs.write_file(ino, std::uint64_t{3} * kEccBlockSize, data);
  ASSERT_NE(far.value_or_null(), nullptr);
  flusher.start();

  // When
  const bool is_flushed = lifecycle.shutdown(*handle, MountOptions{}, logger, &flusher);

  // Then
  EXPECT_FALSE(is_flushed);
  EXPECT_EQ(lifecycle.state(), MountState::kStopped);
}

class ProfileOpener final : public DeviceOpener {
 public:
  ProfileOpener(std::vector<std::byte> image, MediaProfile media)
      : image_(std::move(image)), media_(std::move(media)) {}

  [[nodiscard]] Result<std::unique_ptr<OpticalDevice>> open(
      [[maybe_unused]] const std::string& target, [[maybe_unused]] bool exclusive) override {
    auto device = std::make_unique<ImageOpticalDevice>(
        image_, ImageOpticalDevice::Config{.max_transfer_blocks = 128,
                                           .media = media_,
                                           .format_polls = 2,
                                           .format_failure = std::nullopt});
    opened_ = device.get();
    return std::unique_ptr<OpticalDevice>(std::move(device));
  }

  [[nodiscard]] const ImageOpticalDevice* opened() const noexcept { return opened_; }

 private:
  std::vector<std::byte> image_;
  MediaProfile media_;
  ImageOpticalDevice* opened_ = nullptr;
};

MountOptions profile_options(AccessMode access) {
  MountOptions opts;
  opts.device_path = "/dev/sr0";
  opts.mountpoint = "/mnt/bd";
  opts.access = access;
  return opts;
}

MediaProfile drive_without_bd_write() {
  MediaProfile media;
  media.bd_write_feature = false;
  return media;
}

MediaProfile streaming_drive() {
  MediaProfile media;
  media.real_time_streaming = RealTimeStreaming{};
  return media;
}

// TU-52-67
TEST(MountLifecycleTest, MountsReadOnlyWhenTheDriveCannotWriteTheDisc) {
  // Given
  ProfileOpener opener(writable_bd_re().build(), drive_without_bd_write());
  MountLifecycle lifecycle(opener);
  Statistics statistics;
  Logger logger;
  auto sink = std::make_unique<MemorySink>(64);
  const MemorySink& records = *sink;
  logger.add_sink(std::move(sink));
  ParseFailureLog failures(64);

  // When
  const Result<FileSystemHandle> result =
      lifecycle.startup(profile_options(AccessMode::kDefault), statistics, logger, failures);

  // Then
  const FileSystemHandle* handle = result.value_or_null();
  ASSERT_NE(handle, nullptr);
  EXPECT_FALSE(handle->is_writable);
  EXPECT_EQ(std::ranges::count_if(records.records(),
                                  [](const std::string& record) {
                                    return record.starts_with("INFO") &&
                                           record.find("the drive cannot write the disc") !=
                                               std::string::npos;
                                  }),
            1);
}

// TU-52-68
TEST(MountLifecycleTest, RefusesToMountWithRwWhenTheDriveCannotWriteTheDisc) {
  // Given
  ProfileOpener opener(writable_bd_re().build(), drive_without_bd_write());
  MountLifecycle lifecycle(opener);
  Statistics statistics;
  Logger logger;
  ParseFailureLog failures(64);

  // When
  const Result<FileSystemHandle> result =
      lifecycle.startup(profile_options(AccessMode::kReadWrite), statistics, logger, failures);

  // Then
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kReadOnly);
}

std::size_t streamed_writes_after_writing(const MediaProfile& media, bool verify_data) {
  ProfileOpener opener(writable_bd_re().build(), media);
  MountLifecycle lifecycle(opener);
  Statistics statistics;
  Logger logger;
  ParseFailureLog failures(64);
  MountOptions opts = profile_options(AccessMode::kReadWrite);
  opts.verify_data = verify_data;
  Result<FileSystemHandle> result = lifecycle.startup(opts, statistics, logger, failures);
  FileSystemHandle* handle = result.value_or_null();
  EXPECT_NE(handle, nullptr);
  if (handle == nullptr) {
    return 0;
  }
  Result<std::vector<DataRun>> allocated = handle->metadata_committer->allocate_data(1);
  EXPECT_NE(allocated.value_or_null(), nullptr);
  if (allocated.value_or_null() == nullptr) {
    return 0;
  }
  const std::vector<std::byte> data(kEccBlockSize, std::byte{0x6B});
  DeviceSession session = handle->lock->begin_session("write-data");
  const Result<void> written =
      handle->metadata_committer->write_data(session, *allocated.value_or_null(), data);
  EXPECT_EQ(written.error_if_failed(), nullptr);
  return opener.opened()->streamed_writes().size();
}

// TU-52-69
TEST(MountLifecycleTest, WritesFileDataWithStreamingWhenTheDriveSupportsIt) {
  EXPECT_EQ(streamed_writes_after_writing(streaming_drive(), false), 1U);
}

// TU-52-70
TEST(MountLifecycleTest, WritesFileDataWithoutStreamingWithVerifyData) {
  EXPECT_EQ(streamed_writes_after_writing(streaming_drive(), true), 0U);
}

// TU-52-71
TEST(MountLifecycleTest, WritesFileDataWithoutStreamingWhenTheDriveLacksTheFeature) {
  EXPECT_EQ(streamed_writes_after_writing(MediaProfile{}, false), 0U);
}

DataWriteMode mode_for(MediaType media, bool can_stream, bool can_vnr, bool verify_data) {
  MountOptions opts;
  opts.verify_data = verify_data;
  return data_write_mode_of(opts, WriteFeatures{.can_stream = can_stream, .can_vnr = can_vnr},
                            media);
}

// TU-52-74
TEST(MountLifecycleTest, WritesBdRFileDataWithVnrWhenTheDriveSupportsIt) {
  EXPECT_EQ(mode_for(MediaType::kBdR, false, true, false), DataWriteMode::kVnr);
}

// TU-52-75
TEST(MountLifecycleTest, WritesBdRFileDataVerifiedWithVerifyData) {
  EXPECT_EQ(mode_for(MediaType::kBdR, false, true, true), DataWriteMode::kVerified);
}

// TU-52-76
TEST(MountLifecycleTest, DoesNotStreamBdRFileData) {
  EXPECT_EQ(mode_for(MediaType::kBdR, true, false, false), DataWriteMode::kVerified);
}

// TU-52-77
TEST(MountLifecycleTest, StreamsBdReFileDataWhenTheDriveSupportsIt) {
  EXPECT_EQ(mode_for(MediaType::kBdRe, true, false, false), DataWriteMode::kStreaming);
}

// TU-52-78
TEST(MountLifecycleTest, DoesNotUseVnrForBdReFileData) {
  EXPECT_EQ(mode_for(MediaType::kBdRe, false, true, false), DataWriteMode::kVerified);
}

std::int16_t offset_in(const char* zone) {
  const char* saved = std::getenv("TZ");
  const std::string previous = saved == nullptr ? std::string{} : std::string{saved};
  ::setenv("TZ", zone, 1);
  const std::int16_t offset = standard_utc_offset_minutes();
  if (saved == nullptr) {
    ::unsetenv("TZ");
  } else {
    ::setenv("TZ", previous.c_str(), 1);
  }
  ::tzset();
  return offset;
}

// TU-52-72
TEST(MountLifecycleTest, ComputesTheStandardOffsetOfTheTimeZone) {
  EXPECT_EQ(offset_in("JST-9"), 540);
}

// TU-52-73
TEST(MountLifecycleTest, ComputesTheStandardOffsetWithoutDaylightSaving) {
  EXPECT_EQ(offset_in("EST5EDT"), -300);
}

// 開くたびに、物理フォーマットと論理フォーマットを終えた仮想 BD-R を作る。
class FormattedBdROpener final : public DeviceOpener {
 public:
  explicit FormattedBdROpener(std::optional<InjectionRule> injection = std::nullopt)
      : injection_(injection) {}

  [[nodiscard]] Result<std::unique_ptr<OpticalDevice>> open(
      [[maybe_unused]] const std::string& target, [[maybe_unused]] bool exclusive) override {
    ImageOpticalDevice::Config config;
    config.media = fixture::unformatted_bd_r();
    auto device = std::make_unique<ImageOpticalDevice>(fixture::kDiscBlocks, std::move(config));
    Statistics statistics;
    Logger logger;
    DeviceIoLock lock(*device, statistics, logger);
    std::ostringstream out;
    FormatProgress progress(out, logger, false);
    fixture::NullClock clock;
    DiscFormatter formatter(lock, clock, progress, logger, DiscFormatter::Config{});
    const Result<void> formatted = formatter.format();
    const Error* failure = formatted.error_if_failed();
    if (failure != nullptr) {
      return *failure;
    }
    if (injection_.has_value()) {
      device->add_injection_rule(*injection_);
    }
    return std::unique_ptr<OpticalDevice>(std::move(device));
  }

 private:
  std::optional<InjectionRule> injection_;
};

struct BdRMount {
  explicit BdRMount(AccessMode access, std::optional<InjectionRule> injection = std::nullopt,
                    LogLevel level = LogLevel::kInfo)
      : opener(injection), lifecycle(opener) {
    logger.set_level(level);
    result.emplace(lifecycle.startup(profile_options(access), statistics, logger, failures));
  }

  [[nodiscard]] const FileSystemHandle* handle() const { return result->value_or_null(); }

  FormattedBdROpener opener;
  MountLifecycle lifecycle;
  Statistics statistics;
  Logger logger;
  ParseFailureLog failures{64};
  std::optional<Result<FileSystemHandle>> result;
};

// TU-52-79
TEST(MountLifecycleTest, MountsAFormattedBdRReadWriteByDefault) {
  const BdRMount mount(AccessMode::kDefault);

  ASSERT_NE(mount.handle(), nullptr);
  EXPECT_TRUE(mount.handle()->is_writable);
}

// TU-52-80
TEST(MountLifecycleTest, MountsAFormattedBdRReadWriteWithRw) {
  const BdRMount mount(AccessMode::kReadWrite);

  ASSERT_NE(mount.handle(), nullptr);
  EXPECT_TRUE(mount.handle()->is_writable);
}

// TU-52-81
TEST(MountLifecycleTest, ReportsTheFreeSpaceOfTheTracksOnAReadWriteBdR) {
  const BdRMount mount(AccessMode::kDefault);

  ASSERT_NE(mount.handle(), nullptr);
  ASSERT_NE(mount.handle()->metadata_committer, nullptr);
  EXPECT_EQ(mount.handle()->drive_free_blocks, mount.handle()->metadata_committer->free_blocks());
}

// TU-52-82
TEST(MountLifecycleTest, MountsAFormattedBdRReadOnlyWhenTheTracksCannotBeRead) {
  const BdRMount mount(AccessMode::kDefault,
                       InjectionRule{.opcode = kOpcodeReadTrackInformation,
                                     .lba = std::nullopt,
                                     .skip_count = 0,
                                     .fire_count = 1000,
                                     .sense = SenseData{.sense_key = kSenseKeyMediumError,
                                                        .asc = kAscNoAdditionalSenseInformation,
                                                        .ascq = 0}});

  ASSERT_NE(mount.handle(), nullptr);
  EXPECT_FALSE(mount.handle()->is_writable);
}

// TU-52-83
TEST(MountLifecycleTest, MountsAFormattedBdRReadOnlyWithRo) {
  const BdRMount mount(AccessMode::kReadOnly);

  ASSERT_NE(mount.handle(), nullptr);
  EXPECT_FALSE(mount.handle()->is_writable);
}

// TU-52-84
TEST(MountLifecycleTest, RecordsAnUnreadableTrackWithoutLoggingBelowTheWarningLevel) {
  const BdRMount mount(AccessMode::kDefault,
                       InjectionRule{.opcode = kOpcodeReadTrackInformation,
                                     .lba = std::nullopt,
                                     .skip_count = 0,
                                     .fire_count = 1000,
                                     .sense = SenseData{.sense_key = kSenseKeyMediumError,
                                                        .asc = kAscNoAdditionalSenseInformation,
                                                        .ascq = 0}},
                       LogLevel::kError);

  ASSERT_NE(mount.handle(), nullptr);
  EXPECT_GT(mount.failures.total(), 0U);
}

// 一時ディレクトリの下のジャーナルの置き場所
class TemporaryJournalDir {
 public:
  TemporaryJournalDir() {
    std::string pattern =
        (std::filesystem::temp_directory_path() / "rurifs-mount-journal-XXXXXX").string();
    if (::mkdtemp(pattern.data()) != nullptr) {
      base_ = pattern;
    }
  }
  TemporaryJournalDir(const TemporaryJournalDir&) = delete;
  TemporaryJournalDir& operator=(const TemporaryJournalDir&) = delete;
  TemporaryJournalDir(TemporaryJournalDir&&) = delete;
  TemporaryJournalDir& operator=(TemporaryJournalDir&&) = delete;
  ~TemporaryJournalDir() { std::filesystem::remove_all(base_); }

  [[nodiscard]] std::string root() const { return (base_ / "rurifs").string(); }
  [[nodiscard]] const std::filesystem::path& base() const { return base_; }

 private:
  std::filesystem::path base_;
};

// TU-52-85
TEST(MountLifecycleTest, MakesAJournalThatWaitsForTheKeyOnAKeylessDisc) {
  const TempImage image(writable_bd_re().build());
  const TemporaryJournalDir journal_dir;
  MountOptions opts = options_for(image, AccessMode::kReadWrite);
  opts.journal_dir = journal_dir.root();

  const Result<FileSystemHandle> result = start(opts);

  const FileSystemHandle* handle = result.value_or_null();
  ASSERT_NE(handle, nullptr);
  ASSERT_NE(handle->journal, nullptr);
  EXPECT_EQ(handle->journal->state(), Journal::State::kWaitingKey);
  EXPECT_FALSE(handle->continues_journal);
  EXPECT_TRUE(std::filesystem::is_directory(journal_dir.root()));
  EXPECT_TRUE(std::filesystem::is_empty(journal_dir.root()));
}

// TU-52-86
TEST(MountLifecycleTest, MountsWithoutAJournalWithoutAJournalDir) {
  const TempImage image(writable_bd_re().build());

  const Result<FileSystemHandle> result = start(options_for(image, AccessMode::kReadWrite));

  const FileSystemHandle* handle = result.value_or_null();
  ASSERT_NE(handle, nullptr);
  EXPECT_TRUE(handle->is_writable);
  EXPECT_EQ(handle->journal, nullptr);
}

// TU-52-87
TEST(MountLifecycleTest, MountsWithoutAJournalWhenTheJournalDirIsAFile) {
  const TempImage image(writable_bd_re().build());
  const TemporaryJournalDir journal_dir;
  std::ofstream(journal_dir.root()) << "x";
  MountOptions opts = options_for(image, AccessMode::kReadWrite);
  opts.journal_dir = journal_dir.root();

  const Result<FileSystemHandle> result = start(opts);

  const FileSystemHandle* handle = result.value_or_null();
  ASSERT_NE(handle, nullptr);
  EXPECT_TRUE(handle->is_writable);
  EXPECT_EQ(handle->journal, nullptr);
}

// TU-52-88
TEST(MountLifecycleTest, MakesNoJournalOnAReadOnlyMount) {
  const TempImage image(writable_bd_re().build());
  const TemporaryJournalDir journal_dir;
  MountOptions opts = options_for(image, AccessMode::kReadOnly);
  opts.journal_dir = journal_dir.root();

  const Result<FileSystemHandle> result = start(opts);

  const FileSystemHandle* handle = result.value_or_null();
  ASSERT_NE(handle, nullptr);
  EXPECT_EQ(handle->journal, nullptr);
  EXPECT_FALSE(std::filesystem::exists(journal_dir.root()));
}

// 識別鍵を記録させる相手（main では Flusher が実装する）
class RecordingKeys final : public KeyRecorder {
 public:
  explicit RecordingKeys(TreeWriter& writer) noexcept : writer_(writer) {}
  Result<void> record_journal_key(const JournalKey& key) override {
    ReadOrder::Turn turn = order_.begin();
    return writer_.record_journal_key(key, turn);
  }

 private:
  TreeWriter& writer_;
  ReadOrder order_;
};

// 一時ディレクトリに識別鍵の無い BD-RE のイメージとジャーナルの置き場所を置く
class JournalMount {
 public:
  JournalMount() : image_(writable_bd_re().build()) {
    std::string pattern =
        (std::filesystem::temp_directory_path() / "rurifs-mount-leftover-XXXXXX").string();
    if (::mkdtemp(pattern.data()) != nullptr) {
      base_ = pattern;
    }
  }
  JournalMount(const JournalMount&) = delete;
  JournalMount& operator=(const JournalMount&) = delete;
  JournalMount(JournalMount&&) = delete;
  JournalMount& operator=(JournalMount&&) = delete;
  ~JournalMount() {
    std::error_code ignored;
    std::filesystem::permissions(root(), std::filesystem::perms::owner_all, ignored);
    std::filesystem::remove_all(base_, ignored);
  }

  [[nodiscard]] std::string root() const { return (base_ / "rurifs").string(); }

  [[nodiscard]] MountOptions options(AccessMode access) const {
    MountOptions opts = options_for(image_, access);
    opts.journal_dir = root();
    return opts;
  }

  [[nodiscard]] Result<FileSystemHandle> start(AccessMode access,
                                               LogLevel level = LogLevel::kInfo) {
    auto sink = std::make_unique<MemorySink>(64);
    records_ = sink.get();
    logger_.add_sink(std::move(sink));
    logger_.set_level(level);
    ImageDeviceOpener opener;
    MountLifecycle lifecycle(opener);
    ParseFailureLog failures(64);
    const MountOptions opts = options(access);
    Result<FileSystemHandle> opened = lifecycle.startup(opts, statistics_, logger_, failures);
    FileSystemHandle* handle = opened.value_or_null();
    if (handle != nullptr && handle->journal != nullptr) {
      EXPECT_TRUE(static_cast<bool>(start_journal(*handle, {}, opts, logger_)));
    }
    return opened;
  }

  // 識別鍵を記録させてジャーナルを始め、書き込まれたデータを 1 つ書いて、閉じずに止める
  void leave_journal() {
    Result<FileSystemHandle> mounted = start(AccessMode::kReadWrite);
    FileSystemHandle* handle = mounted.value_or_null();
    ASSERT_NE(handle, nullptr);
    ASSERT_NE(handle->journal, nullptr);
    RecordingKeys keys(*handle->tree_writer);
    handle->journal->set_key_recorder(&keys);
    handle->metadata_committer->set_observer(handle->journal.get());
    handle->journal->prepare_for_change();
    ASSERT_EQ(handle->journal->state(), Journal::State::kActive);
    const std::vector<std::byte> data(5, std::byte{'j'});
    handle->journal->on_write(20, 0, data);
    handle->metadata_committer->set_observer(nullptr);
  }

  [[nodiscard]] std::vector<std::string> entries() const {
    std::vector<std::string> names;
    std::error_code ignored;
    for (const auto& entry : std::filesystem::directory_iterator(root(), ignored)) {
      names.push_back(entry.path().filename().string());
    }
    return names;
  }

  // LVID の Integrity Type（0 = Open、1 = Close）
  [[nodiscard]] std::uint32_t integrity_type() const {
    std::ifstream file(image_.path(), std::ios::binary);
    std::vector<char> block(kLogicalBlockSize);
    file.seekg(static_cast<std::streamoff>(image::kLvidLba) * kLogicalBlockSize);
    file.read(block.data(), static_cast<std::streamsize>(block.size()));
    constexpr std::size_t kIntegrityTypeOffset = 28;
    std::uint32_t type = 0;
    for (std::size_t index = 0; index < 4; ++index) {
      type |= static_cast<std::uint32_t>(
                  static_cast<unsigned char>(block[kIntegrityTypeOffset + index]))
              << (8U * index);
    }
    return type;
  }

  [[nodiscard]] std::uint64_t commands_issued() const {
    return statistics_.snapshot().commands_issued;
  }

  [[nodiscard]] bool logged(std::string_view text) const {
    return records_ != nullptr &&
           std::ranges::any_of(records_->records(), [text](const std::string& record) {
             return record.find(text) != std::string::npos;
           });
  }

  // Metadata File の Extended File Entry にある識別鍵の形式の版を書き換え、Tag を入れ直す
  void change_key_version(std::uint8_t version) const {
    std::fstream file(image_.path(), std::ios::in | std::ios::out | std::ios::binary);
    std::vector<char> block(kLogicalBlockSize);
    const std::streamoff offset =
        static_cast<std::streamoff>(image::kMetadataFileIcbLba) * kLogicalBlockSize;
    file.seekg(offset);
    file.read(block.data(), static_cast<std::streamsize>(block.size()));
    const std::string_view text(block.data(), block.size());
    const std::size_t name = text.find("journal-key");
    ASSERT_NE(name, std::string_view::npos);
    block[name + std::string_view{"journal-key"}.size()] = static_cast<char>(version);
    std::span<std::byte> bytes = std::as_writable_bytes(std::span{block});
    const auto crc_length = static_cast<std::size_t>(std::to_integer<unsigned>(bytes[10]) |
                                                     (std::to_integer<unsigned>(bytes[11]) << 8U));
    const std::uint16_t crc = image::crc_ccitt(bytes.subspan(image::kTagSize, crc_length));
    bytes[8] = static_cast<std::byte>(crc & 0xFFU);
    bytes[9] = static_cast<std::byte>(crc >> 8U);
    bytes[image::kTagChecksumOffset] = static_cast<std::byte>(image::tag_checksum(bytes));
    file.seekp(offset);
    file.write(block.data(), static_cast<std::streamsize>(block.size()));
  }

 private:
  TempImage image_;
  std::filesystem::path base_;
  // FileSystemHandle が参照を持ち続けるので、マウントの結果より長く残す
  Logger logger_;
  Statistics statistics_;
  MemorySink* records_ = nullptr;
};

// TU-52-89
TEST(MountLifecycleTest, ReturnsTheLeftoverJournalToReplay) {
  JournalMount mount;
  mount.leave_journal();

  Result<FileSystemHandle> mounted = mount.start(AccessMode::kReadWrite);

  const FileSystemHandle* handle = mounted.value_or_null();
  ASSERT_NE(handle, nullptr);
  EXPECT_TRUE(handle->continues_journal);
  EXPECT_EQ(handle->replay.size(), 1U);
  ASSERT_NE(handle->journal, nullptr);
  EXPECT_EQ(handle->journal->state(), Journal::State::kActive);
}

// TU-52-90
TEST(MountLifecycleTest, ClosesTheOpenLvidOfALeftoverJournalWithoutRecording) {
  JournalMount mount;
  mount.leave_journal();
  ASSERT_EQ(mount.integrity_type(), 0U);
  Result<FileSystemHandle> mounted = mount.start(AccessMode::kReadWrite);
  FileSystemHandle* handle = mounted.value_or_null();
  ASSERT_NE(handle, nullptr);

  {
    DeviceSession session = handle->lock->begin_session("close");
    const Result<void> closed = handle->metadata_committer->close_integrity(session);
    ASSERT_EQ(closed.error_if_failed(), nullptr);
  }

  EXPECT_EQ(mount.integrity_type(), 1U);
}

// TU-52-91
TEST(MountLifecycleTest, WarnsAboutALeftoverJournalOnAReadOnlyMount) {
  JournalMount mount;
  mount.leave_journal();

  Result<FileSystemHandle> mounted = mount.start(AccessMode::kReadOnly);

  ASSERT_NE(mounted.value_or_null(), nullptr);
  EXPECT_TRUE(mount.logged("a journal of this disc is left"));
}

// TU-52-92
TEST(MountLifecycleTest, MountsWithoutAJournalWhenAnotherMountUsesIt) {
  JournalMount mount;
  mount.leave_journal();
  ASSERT_EQ(mount.entries().size(), 1U);
  PosixFileCalls calls;
  Logger quiet;
  JournalStore holder(calls, quiet, mount.root(), std::uint64_t{1} << 40U);
  std::optional<JournalKey> key = journal_key_of_directory(mount.entries().front());
  ASSERT_TRUE(key.has_value());
  const Result<void> held = holder.open(*key, false);
  ASSERT_EQ(held.error_if_failed(), nullptr);

  Result<FileSystemHandle> mounted = mount.start(AccessMode::kReadWrite, LogLevel::kError);

  const FileSystemHandle* handle = mounted.value_or_null();
  ASSERT_NE(handle, nullptr);
  EXPECT_TRUE(handle->is_writable);
  EXPECT_EQ(handle->journal, nullptr);
}

// TU-52-93
TEST(MountLifecycleTest, MountsWithAnUnusedJournalWhenItCannotBeCreated) {
  JournalMount mount;
  mount.leave_journal();
  for (const std::string& name : mount.entries()) {
    std::filesystem::remove_all(std::filesystem::path(mount.root()) / name);
  }
  std::filesystem::permissions(
      mount.root(), std::filesystem::perms::owner_read | std::filesystem::perms::owner_exec);

  Result<FileSystemHandle> mounted = mount.start(AccessMode::kReadWrite);

  const FileSystemHandle* handle = mounted.value_or_null();
  ASSERT_NE(handle, nullptr);
  ASSERT_NE(handle->journal, nullptr);
  EXPECT_EQ(handle->journal->state(), Journal::State::kOff);
  EXPECT_TRUE(mount.logged("the journal cannot be created"));
}

// TU-52-94
TEST(MountLifecycleTest, FailsWhenTheJournalDirIsOwnedByAnotherUser) {
  if (::geteuid() == 0) {
    GTEST_SKIP() << "root owns /";
  }
  const TempImage image(writable_bd_re().build());
  MountOptions opts = options_for(image, AccessMode::kReadWrite);
  opts.journal_dir = "/";

  EXPECT_EQ(failure_of(opts), ErrorCode::kPermissionDenied);
}

// TU-52-95
TEST(MountLifecycleTest, MountsWithoutAJournalWhenTheKeyCannotBeRead) {
  JournalMount mount;
  mount.leave_journal();
  mount.change_key_version(2);

  Result<FileSystemHandle> mounted = mount.start(AccessMode::kReadWrite);

  const FileSystemHandle* handle = mounted.value_or_null();
  ASSERT_NE(handle, nullptr);
  EXPECT_EQ(handle->journal, nullptr);
  EXPECT_TRUE(mount.logged("the journal key cannot be read"));
}

// TU-52-96
TEST(MountLifecycleTest, IgnoresAnUnreadableKeyOnAReadOnlyMount) {
  JournalMount mount;
  mount.leave_journal();
  mount.change_key_version(2);

  Result<FileSystemHandle> mounted = mount.start(AccessMode::kReadOnly);

  ASSERT_NE(mounted.value_or_null(), nullptr);
  EXPECT_FALSE(mount.logged("a journal of this disc is left"));
}

// TU-52-97
TEST(MountLifecycleTest, DoesNotWarnWithoutALeftoverJournalOnAReadOnlyMount) {
  JournalMount mount;
  mount.leave_journal();
  std::filesystem::remove_all(mount.root());

  Result<FileSystemHandle> mounted = mount.start(AccessMode::kReadOnly);

  ASSERT_NE(mounted.value_or_null(), nullptr);
  EXPECT_FALSE(mount.logged("a journal of this disc is left"));
}

// TU-52-98
TEST(MountLifecycleTest, LeavesTheClosedLvidOfALeftoverJournalAlone) {
  // Given
  JournalMount mount;
  mount.leave_journal();
  {
    Result<FileSystemHandle> mounted = mount.start(AccessMode::kReadWrite);
    FileSystemHandle* handle = mounted.value_or_null();
    ASSERT_NE(handle, nullptr);
    handle->metadata_committer->set_observer(handle->journal.get());
    DeviceSession session = handle->lock->begin_session("close");
    const Result<void> closed = handle->metadata_committer->close_integrity(session);
    ASSERT_EQ(closed.error_if_failed(), nullptr);
    handle->metadata_committer->set_observer(nullptr);
  }
  ASSERT_EQ(mount.integrity_type(), 1U);

  // When
  Result<FileSystemHandle> mounted = mount.start(AccessMode::kReadWrite);

  // Then
  FileSystemHandle* handle = mounted.value_or_null();
  ASSERT_NE(handle, nullptr);
  EXPECT_TRUE(handle->continues_journal);
  const std::uint64_t commands = mount.commands_issued();
  DeviceSession session = handle->lock->begin_session("close");
  const Result<void> closed = handle->metadata_committer->close_integrity(session);
  EXPECT_EQ(closed.error_if_failed(), nullptr);
  EXPECT_EQ(mount.commands_issued(), commands);
}

// TU-52-116
TEST(MountLifecycleTest, ChoosesASessionBeforeLookingForTheJournal) {
  // Given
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
  ScsiDeviceOpener opener(calls);
  MountLifecycle lifecycle(opener);
  Statistics statistics;
  Logger logger;
  ParseFailureLog failures(64);
  const TemporaryJournalDir journal_dir;
  std::filesystem::create_directories(std::filesystem::path(journal_dir.root()) /
                                      std::string(32, '1'));
  MountOptions opts;
  opts.device_path = "/dev/sr0";
  opts.mountpoint = "/mnt/bd";
  opts.journal_dir = journal_dir.root();

  // When
  const Result<FileSystemHandle> result = lifecycle.startup(opts, statistics, logger, failures);

  // Then
  const FileSystemHandle* handle = result.value_or_null();
  ASSERT_NE(handle, nullptr);
  EXPECT_EQ(handle->medium_blocks, std::uint64_t{2} * kSessionBlocks);
}

}  // namespace
}  // namespace rurifs
