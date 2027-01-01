#include "rurifs/udf/metadata_reads.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "rurifs/common/error.hpp"
#include "rurifs/common/logger.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/common/statistics.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/device/device_io_lock.hpp"
#include "rurifs/device/sense_data.hpp"
#include "rurifs/virtual_disc/image_optical_device.hpp"
#include "support/fixture/command_log.hpp"
#include "support/fixture/failing_reads.hpp"

namespace rurifs {
namespace {

using fixture::kRead10Opcode;

constexpr Lba kEcc = kLogicalBlocksPerEccBlock;
constexpr std::uint64_t kDiscBlocks = 32 * kEcc;
constexpr std::uint32_t kMaxTransferBlocks = 4 * kEcc;

std::vector<std::byte> block_of(Lba lba) {
  std::vector<std::byte> block(kLogicalBlockSize, std::byte{0x5A});
  block[0] = static_cast<std::byte>(lba & 0xFFU);
  block[1] = static_cast<std::byte>(lba >> 8U);
  return block;
}

// どのブロックにも、自分の LBA が入っているディスク
std::vector<std::byte> numbered_image() {
  std::vector<std::byte> image;
  for (Lba lba = 0; lba < kDiscBlocks; ++lba) {
    const std::vector<std::byte> block = block_of(lba);
    image.insert(image.end(), block.begin(), block.end());
  }
  return image;
}

ImageOpticalDevice::Config small_transfers() {
  ImageOpticalDevice::Config config;
  config.max_transfer_blocks = kMaxTransferBlocks;
  return config;
}

struct NumberedDisc {
  ImageOpticalDevice device{numbered_image(), small_transfers()};
  fixture::CommandLog log{device};
  Statistics statistics;
  Logger logger;
  DeviceIoLock lock{log, statistics, logger};
  DeviceSession session = lock.begin_session("read");
  MetadataReads reads{session};
};

bool holds(Result<std::vector<std::byte>> taken, Lba lba) {
  const std::vector<std::byte>* block = taken.value_or_null();
  return block != nullptr && *block == block_of(lba);
}

// TU-117-01
TEST(MetadataReadsTest, ReadsTheEccBlocksInTheOrderOfTheirAddresses) {
  NumberedDisc disc;

  disc.reads.prepare({(20 * kEcc) + 3, (2 * kEcc) + 1, 9 * kEcc});

  EXPECT_EQ(disc.log.lbas_of(kRead10Opcode), (std::vector<Lba>{2 * kEcc, 9 * kEcc, 20 * kEcc}));
}

// TU-117-02
TEST(MetadataReadsTest, ReadsAnEccBlockOnce) {
  NumberedDisc disc;

  disc.reads.prepare({kEcc + 7, kEcc, kEcc + 31});

  EXPECT_TRUE(holds(disc.reads.take(kEcc), kEcc));
  EXPECT_TRUE(holds(disc.reads.take(kEcc + 7), kEcc + 7));
  EXPECT_TRUE(holds(disc.reads.take(kEcc + 31), kEcc + 31));
  EXPECT_EQ(disc.log.lbas_of(kRead10Opcode), std::vector<Lba>{kEcc});
}

// TU-117-03
TEST(MetadataReadsTest, ReadsAdjacentEccBlocksInOneCommand) {
  NumberedDisc disc;

  disc.reads.prepare({(3 * kEcc) + 5, (2 * kEcc) + 5});

  EXPECT_EQ(disc.log.lbas_of(kRead10Opcode), std::vector<Lba>{2 * kEcc});
  EXPECT_TRUE(holds(disc.reads.take((3 * kEcc) + 5), (3 * kEcc) + 5));
}

// TU-117-04
TEST(MetadataReadsTest, KeepsToTheLargestTransfer) {
  // Given
  NumberedDisc disc;
  std::vector<Lba> lbas;
  for (Lba ecc = 1; ecc <= 6; ++ecc) {
    lbas.push_back(ecc * kEcc);
  }

  // When
  disc.reads.prepare(lbas);

  // Then
  EXPECT_EQ(disc.log.lbas_of(kRead10Opcode), (std::vector<Lba>{kEcc, 5 * kEcc}));
  EXPECT_TRUE(std::ranges::all_of(disc.log.commands, [](const fixture::Command& command) {
    return command.blocks <= kMaxTransferBlocks;
  }));
}

// TU-117-05
TEST(MetadataReadsTest, ReadsABlockThatWasNotPrepared) {
  NumberedDisc disc;

  EXPECT_TRUE(holds(disc.reads.take(kEcc + 3), kEcc + 3));

  ASSERT_EQ(disc.log.commands.size(), 1U);
  EXPECT_EQ(disc.log.commands.front().lba, kEcc + 3);
  EXPECT_EQ(disc.log.commands.front().blocks, 1U);
}

// TU-117-06
TEST(MetadataReadsTest, ReturnsABlockWhoseNeighbourCannotBeRead) {
  // Given: まとめて読む READ(10) だけが失敗する
  NumberedDisc disc;
  disc.device.inject_read_error(kEcc, SenseData{0x03, 0x11, 0x00});

  // When
  disc.reads.prepare({kEcc + 3});

  // Then
  EXPECT_TRUE(holds(disc.reads.take(kEcc + 3), kEcc + 3));
}

// TU-117-07
TEST(MetadataReadsTest, FailsForABlockThatCannotBeRead) {
  // Given
  NumberedDisc disc;
  fixture::fail_reads_of(disc.device, kEcc + 3, 100);

  // When
  disc.reads.prepare({kEcc + 3});
  const Result<std::vector<std::byte>> taken = disc.reads.take(kEcc + 3);

  // Then
  ASSERT_NE(taken.error_if_failed(), nullptr);
  EXPECT_EQ(taken.error_if_failed()->code, ErrorCode::kDeviceIo);
}

// TU-117-08
TEST(MetadataReadsTest, ReleasesABlockWhenItIsTaken) {
  // Given
  NumberedDisc disc;
  disc.reads.prepare({kEcc + 3});
  ASSERT_TRUE(holds(disc.reads.take(kEcc + 3), kEcc + 3));

  // When
  EXPECT_TRUE(holds(disc.reads.take(kEcc + 3), kEcc + 3));

  // Then
  EXPECT_EQ(disc.log.lbas_of(kRead10Opcode), (std::vector<Lba>{kEcc, kEcc + 3}));
}

// TU-117-09
TEST(MetadataReadsTest, SendsNoCommandForNoBlock) {
  NumberedDisc disc;

  disc.reads.prepare({});

  EXPECT_TRUE(disc.log.commands.empty());
}

}  // namespace
}  // namespace rurifs
