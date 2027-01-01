#include "rurifs/virtual_disc/image_file.hpp"

#include <gtest/gtest.h>
#include <unistd.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "rurifs/common/error.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/device/media_info.hpp"
#include "rurifs/device/optical_device.hpp"
#include "rurifs/device/sense_data.hpp"
#include "rurifs/virtual_disc/image_buffer.hpp"
#include "rurifs/virtual_disc/image_optical_device.hpp"
#include "rurifs/virtual_disc/media_state_file.hpp"

namespace rurifs {
namespace {

constexpr std::chrono::milliseconds kTimeout{1000};
constexpr std::size_t kImageBlocks = 64;

class ImageFileTest : public testing::Test {
 protected:
  void SetUp() override {
    directory_ = std::filesystem::temp_directory_path() /
                 ("rurifs_image_" + std::to_string(::getpid()) + "_" +
                  testing::UnitTest::GetInstance()->current_test_info()->name());
    std::filesystem::create_directories(directory_);
  }

  void TearDown() override {
    std::error_code code;
    std::filesystem::permissions(directory_, std::filesystem::perms::owner_all,
                                 std::filesystem::perm_options::add, code);
    std::filesystem::remove_all(directory_, code);
  }

  std::filesystem::path directory_;
};

// TU-09-21
TEST_F(ImageFileTest, LoadsWholeFile) {
  const std::filesystem::path path = directory_ / "image.bin";
  {
    std::ofstream stream(path, std::ios::binary);
    stream << "abc";
  }

  const auto result = load_image_file(path);

  const ImageBuffer* image = result.value_or_null();
  ASSERT_NE(image, nullptr);
  ASSERT_EQ(image->size(), 3U);
  EXPECT_EQ(image->bytes()[0], std::byte{'a'});
  EXPECT_EQ(image->bytes()[2], std::byte{'c'});
}

// TU-09-22
TEST_F(ImageFileTest, MissingFileIsDeviceNotFound) {
  const auto result = load_image_file(directory_ / "absent.bin");

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceNotFound);
}

// TU-09-23
TEST_F(ImageFileTest, DirectoryIsDeviceIo) {
  const auto result = load_image_file(directory_);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
}

// TU-09-24
TEST_F(ImageFileTest, UnreadableFileIsDeviceIo) {
  if (::geteuid() == 0) {
    GTEST_SKIP() << "root bypasses file permissions";
  }

  const std::filesystem::path path = directory_ / "locked.bin";
  {
    std::ofstream stream(path, std::ios::binary);
    stream << "x";
  }
  std::filesystem::permissions(path, std::filesystem::perms::none);

  const auto result = load_image_file(path);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
}

// TU-09-173
TEST_F(ImageFileTest, ImageLargerThanMemoryIsDeviceIo) {
  // Given
  std::ifstream overcommit("/proc/sys/vm/overcommit_memory");
  int mode = 0;
  overcommit >> mode;
  if (mode == 1) {
    GTEST_SKIP() << "overcommit_memory 1 maps any size";
  }
  constexpr std::uintmax_t kHugeBytes = std::uintmax_t{1} << 43U;
  const std::filesystem::path path = directory_ / "huge.bin";
  {
    const std::ofstream stream(path, std::ios::binary);
  }
  std::filesystem::resize_file(path, kHugeBytes);

  // When
  const auto result = load_image_file(path);

  // Then
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
}

class ImageFileWriterTest : public testing::Test {
 protected:
  void SetUp() override {
    directory_ = std::filesystem::temp_directory_path() /
                 ("rurifs_image_file_" + std::to_string(::getpid()) + "_" +
                  testing::UnitTest::GetInstance()->current_test_info()->name());
    std::filesystem::create_directories(directory_);
    image_ = directory_ / "disc.img";
  }

  void TearDown() override {
    std::error_code code;
    std::filesystem::remove_all(directory_, code);
  }

  void write_image() const {
    std::ofstream stream(image_, std::ios::binary);
    const std::string zeros(kImageBlocks * kLogicalBlockSize, '\0');
    stream << zeros;
  }

  void write_state(const MediaProfile& media) const {
    std::ofstream stream(media_state_path(image_), std::ios::binary);
    stream << format_media_state(media);
  }

  [[nodiscard]] std::unique_ptr<ImageOpticalDevice> open(ImageAccess access) const {
    Result<std::unique_ptr<ImageOpticalDevice>> result = open_image_device(image_, access);
    std::unique_ptr<ImageOpticalDevice>* device = result.value_or_null();
    if (device == nullptr) {
      return nullptr;
    }
    return std::move(*device);
  }

  [[nodiscard]] static std::string file_text(const std::filesystem::path& path) {
    std::ifstream stream(path, std::ios::binary);
    return {std::istreambuf_iterator<char>{stream}, std::istreambuf_iterator<char>{}};
  }

  std::filesystem::path directory_;
  std::filesystem::path image_;
};

MediaProfile tracked_bd_r() {
  MediaProfile media;
  media.current_profile = kProfileBdRSequential;
  media.disc_status = 1;
  media.unrecorded_from_tracks = true;
  media.tracks = {TrackProfile{.session = 1,
                               .start = 0,
                               .size = kImageBlocks,
                               .next_writable_address = 0,
                               .last_recorded_address = 0,
                               .next_writable_valid = true,
                               .last_recorded_valid = false,
                               .free_blocks = kImageBlocks}};
  return media;
}

CommandOutcome outcome_of(const Result<CommandOutcome>& result) {
  const CommandOutcome* outcome = result.value_or_null();
  if (outcome == nullptr) {
    return CommandOutcome{.status = 0xFF, .sense = std::nullopt, .transferred = 0};
  }
  return *outcome;
}

CommandOutcome write_blocks(ImageOpticalDevice& device, std::uint32_t lba, std::uint32_t count,
                            std::byte fill) {
  std::array<std::byte, kWrite12CdbSize> cdb{};
  cdb[0] = std::byte{kOpcodeWrite12};
  scsi_put_be32(cdb, 2, lba);
  scsi_put_be32(cdb, 6, count);
  std::vector<std::byte> payload(static_cast<std::size_t>(count) * kLogicalBlockSize, fill);
  DataBuffer data{DataBuffer::Direction::kToDevice, std::span{payload}};
  return outcome_of(device.execute(cdb, data, kTimeout));
}

CommandOutcome write_block(ImageOpticalDevice& device, std::uint32_t lba, std::byte fill) {
  std::array<std::byte, kWrite12CdbSize> cdb{};
  cdb[0] = std::byte{kOpcodeWrite12};
  scsi_put_be32(cdb, 2, lba);
  scsi_put_be32(cdb, 6, 1);
  std::vector<std::byte> payload(kLogicalBlockSize, fill);
  DataBuffer data{DataBuffer::Direction::kToDevice, std::span{payload}};
  return outcome_of(device.execute(cdb, data, kTimeout));
}

CommandOutcome synchronize(ImageOpticalDevice& device) {
  std::array<std::byte, kSynchronizeCacheCdbSize> cdb{};
  cdb[0] = std::byte{kOpcodeSynchronizeCache};
  DataBuffer none{};
  return outcome_of(device.execute(cdb, none, kTimeout));
}

struct ReadBack {
  CommandOutcome outcome;
  std::vector<std::byte> bytes;
};

ReadBack read_block(ImageOpticalDevice& device, std::uint32_t lba) {
  ReadBack read{.outcome = {}, .bytes = std::vector<std::byte>(kLogicalBlockSize, std::byte{0xEE})};
  std::array<std::byte, kRead10CdbSize> cdb{};
  cdb[0] = std::byte{kOpcodeRead10};
  scsi_put_be32(cdb, 2, lba);
  scsi_put_be16(cdb, 7, 1);
  DataBuffer data{DataBuffer::Direction::kFromDevice, std::span{read.bytes}};
  read.outcome = outcome_of(device.execute(cdb, data, kTimeout));
  return read;
}

std::array<std::byte, kRead10CdbSize> parameter_cdb(std::uint8_t opcode, std::uint16_t length) {
  std::array<std::byte, kRead10CdbSize> cdb{};
  cdb[0] = std::byte{opcode};
  scsi_put_be16(cdb, 7, length);
  return cdb;
}

DiscStatus disc_status(ImageOpticalDevice& device) {
  std::array<std::byte, kDiscInformationResponseSize> response{};
  DataBuffer data{DataBuffer::Direction::kFromDevice, std::span{response}};
  static_cast<void>(device.execute(
      parameter_cdb(kOpcodeReadDiscInformation, kDiscInformationResponseSize), data, kTimeout));
  const Result<DiscInformation> parsed = parse_disc_information(response);
  const DiscInformation* info = parsed.value_or_null();
  return info == nullptr ? DiscStatus::kOther : info->status;
}

TrackInformation first_track(ImageOpticalDevice& device) {
  std::array<std::byte, kTrackInformationResponseSize> response{};
  DataBuffer data{DataBuffer::Direction::kFromDevice, std::span{response}};
  std::array<std::byte, kRead10CdbSize> cdb =
      parameter_cdb(kOpcodeReadTrackInformation, kTrackInformationResponseSize);
  cdb[1] = std::byte{1};
  scsi_put_be32(cdb, 2, 1);
  static_cast<void>(device.execute(cdb, data, kTimeout));
  const Result<TrackInformation> parsed = parse_track_information(response);
  const TrackInformation* info = parsed.value_or_null();
  return info == nullptr ? TrackInformation{} : *info;
}

void expect_device_io(const Error* error) {
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
}

// TU-69-01
TEST_F(ImageFileWriterTest, OpensAnImageWithoutAStateFileInTheDefaultState) {
  // Given
  write_image();

  // When
  const std::unique_ptr<ImageOpticalDevice> device = open(ImageAccess::kReadOnly);

  // Then
  ASSERT_NE(device, nullptr);
  EXPECT_EQ(disc_status(*device), DiscStatus::kFinalized);
}

// TU-69-02
TEST_F(ImageFileWriterTest, OpensAnImageInTheStateOfItsStateFile) {
  // Given
  write_image();
  MediaProfile media;
  media.disc_status = 1;
  write_state(media);

  // When
  const std::unique_ptr<ImageOpticalDevice> device = open(ImageAccess::kReadOnly);

  // Then
  ASSERT_NE(device, nullptr);
  EXPECT_EQ(disc_status(*device), DiscStatus::kIncomplete);
}

// TU-69-03
TEST_F(ImageFileWriterTest, FailsWhenTheImageDoesNotExist) {
  const Result<std::unique_ptr<ImageOpticalDevice>> result =
      open_image_device(image_, ImageAccess::kReadOnly);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceNotFound);
}

// TU-69-04
TEST_F(ImageFileWriterTest, FailsWhenTheStateFileIsMalformed) {
  // Given
  write_image();
  {
    std::ofstream stream(media_state_path(image_), std::ios::binary);
    stream << "rurifs-media-state 2\n";
  }

  // When
  const Result<std::unique_ptr<ImageOpticalDevice>> result =
      open_image_device(image_, ImageAccess::kReadOnly);

  // Then
  expect_device_io(result.error_if_failed());
}

// TU-69-05
TEST_F(ImageFileWriterTest, FailsWhenTheStateFileCannotBeRead) {
  // Given
  write_image();
  std::filesystem::create_directory(media_state_path(image_));

  // When
  const Result<std::unique_ptr<ImageOpticalDevice>> result =
      open_image_device(image_, ImageAccess::kReadOnly);

  // Then
  expect_device_io(result.error_if_failed());
}

// TU-69-06
TEST_F(ImageFileWriterTest, ReadsRecordedDataAfterReopening) {
  // Given
  write_image();
  write_state(tracked_bd_r());
  {
    const std::unique_ptr<ImageOpticalDevice> writer = open(ImageAccess::kReadWrite);
    ASSERT_NE(writer, nullptr);
    ASSERT_EQ(write_block(*writer, 0, std::byte{0x5A}).status, kScsiStatusGood);
    ASSERT_EQ(synchronize(*writer).status, kScsiStatusGood);
  }

  // When
  const std::unique_ptr<ImageOpticalDevice> reader = open(ImageAccess::kReadOnly);
  ASSERT_NE(reader, nullptr);
  const ReadBack read = read_block(*reader, 0);

  // Then
  EXPECT_EQ(read.outcome.status, kScsiStatusGood);
  EXPECT_EQ(read.bytes[0], std::byte{0x5A});
}

// TU-69-07
TEST_F(ImageFileWriterTest, KeepsTheTrackStateAfterReopening) {
  // Given
  write_image();
  write_state(tracked_bd_r());
  {
    const std::unique_ptr<ImageOpticalDevice> writer = open(ImageAccess::kReadWrite);
    ASSERT_NE(writer, nullptr);
    ASSERT_EQ(write_block(*writer, 0, std::byte{0x5A}).status, kScsiStatusGood);
    ASSERT_EQ(synchronize(*writer).status, kScsiStatusGood);
  }

  // When
  const std::unique_ptr<ImageOpticalDevice> reader = open(ImageAccess::kReadOnly);
  ASSERT_NE(reader, nullptr);
  const TrackInformation track = first_track(*reader);

  // Then
  EXPECT_TRUE(track.last_recorded_valid);
  EXPECT_EQ(track.last_recorded_address, 31U);
  EXPECT_TRUE(track.next_writable_valid);
  EXPECT_EQ(track.next_writable_address, 32U);
}

// TU-69-08
TEST_F(ImageFileWriterTest, KeepsUnrecordedBlocksUnrecordedAfterReopening) {
  // Given
  write_image();
  write_state(tracked_bd_r());
  {
    const std::unique_ptr<ImageOpticalDevice> writer = open(ImageAccess::kReadWrite);
    ASSERT_NE(writer, nullptr);
    ASSERT_EQ(write_block(*writer, 0, std::byte{0x5A}).status, kScsiStatusGood);
    ASSERT_EQ(synchronize(*writer).status, kScsiStatusGood);
  }

  // When
  const std::unique_ptr<ImageOpticalDevice> reader = open(ImageAccess::kReadOnly);
  ASSERT_NE(reader, nullptr);
  const ReadBack read = read_block(*reader, 32);

  // Then
  ASSERT_TRUE(read.outcome.sense.has_value());
  EXPECT_EQ(read.outcome.sense->sense_key, kSenseKeyBlankCheck);
}

// TU-69-09
TEST_F(ImageFileWriterTest, LeavesTheFilesUnchangedWhenOpenedReadOnly) {
  // Given
  write_image();
  write_state(tracked_bd_r());
  const std::string image_before = file_text(image_);
  const std::string state_before = file_text(media_state_path(image_));
  const std::unique_ptr<ImageOpticalDevice> device = open(ImageAccess::kReadOnly);
  ASSERT_NE(device, nullptr);

  // When
  ASSERT_EQ(write_block(*device, 0, std::byte{0x5A}).status, kScsiStatusGood);
  ASSERT_EQ(synchronize(*device).status, kScsiStatusGood);

  // Then
  EXPECT_EQ(file_text(image_), image_before);
  EXPECT_EQ(file_text(media_state_path(image_)), state_before);
}

// TU-69-10
TEST_F(ImageFileWriterTest, CreatesTheStateFileOnTheFirstRecord) {
  // Given
  write_image();
  const std::unique_ptr<ImageOpticalDevice> device = open(ImageAccess::kReadWrite);
  ASSERT_NE(device, nullptr);

  // When
  ASSERT_EQ(write_block(*device, 0, std::byte{0x5A}).status, kScsiStatusGood);
  ASSERT_EQ(synchronize(*device).status, kScsiStatusGood);

  // Then
  EXPECT_TRUE(std::filesystem::is_regular_file(media_state_path(image_)));
}

// TU-69-11
TEST_F(ImageFileWriterTest, FailsWhenTheImageFileIsMissing) {
  // Given
  ImageFileWriter writer(image_);
  const std::vector<std::byte> data(kLogicalBlockSize, std::byte{0x5A});

  // When
  const Result<void> result = writer.recorded(0, data, MediaProfile{});

  // Then
  expect_device_io(result.error_if_failed());
}

// TU-69-12
TEST_F(ImageFileWriterTest, FailsWhenTheStateFileCannotBeReplaced) {
  // Given
  write_image();
  std::filesystem::create_directory(media_state_path(image_));
  ImageFileWriter writer(image_);
  const std::vector<std::byte> data(kLogicalBlockSize, std::byte{0x5A});

  // When
  const Result<void> result = writer.recorded(0, data, MediaProfile{});

  // Then
  expect_device_io(result.error_if_failed());
}

// TU-69-13
TEST_F(ImageFileWriterTest, FailsWhenTheTemporaryStateFileCannotBeWritten) {
  // Given
  write_image();
  std::filesystem::path temporary = media_state_path(image_);
  temporary += ".tmp";
  std::filesystem::create_directory(temporary);
  ImageFileWriter writer(image_);
  const std::vector<std::byte> data(kLogicalBlockSize, std::byte{0x5A});

  // When
  const Result<void> result = writer.recorded(0, data, MediaProfile{});

  // Then
  expect_device_io(result.error_if_failed());
}

// TU-69-14
TEST_F(ImageFileWriterTest, ReopensAtTheRecordedEndWhenPendingDataWasLost) {
  // Given
  write_image();
  write_state(tracked_bd_r());
  {
    const std::unique_ptr<ImageOpticalDevice> writer = open(ImageAccess::kReadWrite);
    ASSERT_NE(writer, nullptr);
    ASSERT_EQ(write_blocks(*writer, 0, 40, std::byte{0x5A}).status, kScsiStatusGood);
  }

  // When
  const std::unique_ptr<ImageOpticalDevice> reader = open(ImageAccess::kReadOnly);
  ASSERT_NE(reader, nullptr);
  const TrackInformation track = first_track(*reader);

  // Then
  EXPECT_TRUE(track.next_writable_valid);
  EXPECT_EQ(track.next_writable_address, 32U);
  EXPECT_TRUE(track.last_recorded_valid);
  EXPECT_EQ(track.last_recorded_address, 31U);
}

}  // namespace
}  // namespace rurifs
