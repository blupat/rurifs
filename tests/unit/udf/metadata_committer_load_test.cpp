#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "rurifs/common/result.hpp"
#include "rurifs/common/statistics.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/device/device_io_lock.hpp"
#include "rurifs/device/sense_data.hpp"
#include "rurifs/udf/free_space.hpp"
#include "rurifs/udf/metadata_committer.hpp"
#include "rurifs/udf/xattr_space.hpp"
#include "support/fixture/bdr_volume.hpp"
#include "support/fixture/command_log.hpp"
#include "support/fixture/writable_volume.hpp"

namespace rurifs {
namespace {

using fixture::Command;
using fixture::CommandLog;
using fixture::kRead10Opcode;
using fixture::kWrite12Opcode;
using fixture::metadata_block;
using fixture::WritableVolume;

constexpr std::size_t kAttributeIcbBlockOffset = 140;
constexpr std::size_t kExtendedAttributesLengthOffset = 208;
constexpr std::size_t kAllocationLengthOffset = 212;
constexpr std::size_t kAllocationOffset = 216;
constexpr std::size_t kLongAdSize = 16;

Lba ecc_of(std::uint32_t block) {
  return fixture::kMetadataLba + (block - (block % kLogicalBlocksPerEccBlock));
}

std::uint32_t le32_of(const std::vector<std::byte>& block, std::size_t offset) {
  std::uint32_t value = 0;
  for (std::size_t index = 0; index < 4; ++index) {
    value |= std::to_integer<std::uint32_t>(block[offset + index]) << (8 * index);
  }
  return value;
}

// 新しいメタデータを、記録ごとに別の ECC ブロックへ置く BD-RE
class LoadDisc {
 public:
  LoadDisc() : volume_(fixture::kRoomyDiscBlocks) {
    if (!volume_.format() || !volume_.populate()) {
      return;
    }
    std::optional<fixture::MountedVolume> mounted = volume_.mount();
    if (mounted.has_value()) {
      committer_.emplace(*commit_targets_of(mounted->layout, fixture::kDataStartBlock),
                         std::move(*mounted->free_space), volume_.logger(),
                         DataWriteMode::kVerified, 0);
    }
  }

  [[nodiscard]] bool is_ready() const noexcept { return committer_.has_value(); }
  [[nodiscard]] WritableVolume& volume() noexcept { return volume_; }

  [[nodiscard]] Result<std::vector<LogicalBlockAddress>> commit(const CommitRequest& request) {
    CommandLog log(volume_.device());
    Statistics statistics;
    DeviceIoLock lock(log, statistics, volume_.logger());
    DeviceSession session = lock.begin_session("commit");
    Result<std::vector<LogicalBlockAddress>> committed = committer_->commit(session, request);
    commands_ = std::move(log.commands);
    return committed;
  }

  [[nodiscard]] bool records(const CommitRequest& request) {
    const Result<std::vector<LogicalBlockAddress>> committed = commit(request);
    return committed.error_if_failed() == nullptr;
  }

  // 新しいファイルを 1 つ作り、File Entry のブロックを返す。失敗したら 0
  [[nodiscard]] std::uint32_t create_file() {
    const std::uint64_t id = next_id_++;
    const Result<std::vector<LogicalBlockAddress>> committed =
        commit(fixture::creating_in(metadata_block(fixture::kRootBlock), {}, "new", id, false));
    const std::vector<LogicalBlockAddress>* placed = committed.value_or_null();
    return placed == nullptr ? 0 : placed->front().logical_block_number;
  }

  // 続かない ECC ブロックに File Entry がある `count` 個のファイル
  [[nodiscard]] std::vector<std::uint32_t> create_apart(std::size_t count) {
    std::vector<std::uint32_t> blocks;
    while (blocks.size() < count) {
      static_cast<void>(create_file());
      blocks.push_back(create_file());
    }
    return blocks;
  }

  // 最後の記録が最初に読んだ`count`個の位置
  [[nodiscard]] std::vector<Lba> first_reads(std::size_t count) const {
    std::vector<Lba> lbas = reads_in(commands_.begin(), commands_.end());
    lbas.resize(std::min(count, lbas.size()));
    return lbas;
  }

  // 最後の記録が、LVID に触れる前に Metadata Partition から読んだ位置
  [[nodiscard]] std::vector<Lba> reads_before_opening() const {
    std::vector<Lba> lbas = reads_in(
        commands_.begin(), std::ranges::find(commands_, fixture::kIntegrityLba, &Command::lba));
    std::erase_if(lbas, [](Lba lba) { return lba < fixture::kMetadataLba; });
    return lbas;
  }

  // 最後の記録が、LVID を Open にした後に読んだ位置
  [[nodiscard]] std::vector<Lba> reads_after_opening() const {
    const auto opened = std::ranges::find_if(commands_, [](const Command& command) {
      return command.opcode == kWrite12Opcode && command.lba == fixture::kIntegrityLba;
    });
    return reads_in(opened, commands_.end());
  }

  [[nodiscard]] std::vector<std::byte> read(std::uint32_t block) {
    return volume_.read_lba(fixture::kMetadataLba + block);
  }

  // File Entry の最後の long_ad が指すブロック
  [[nodiscard]] std::uint32_t last_allocation(std::uint32_t entry_block) {
    const std::vector<std::byte> entry = read(entry_block);
    const std::size_t end = kAllocationOffset + le32_of(entry, kExtendedAttributesLengthOffset) +
                            le32_of(entry, kAllocationLengthOffset);
    return le32_of(entry, end - kLongAdSize + 4);
  }

  // File Entry に入らない数のエクステントを記録し、Allocation Extent Descriptor のブロックを返す
  [[nodiscard]] std::uint32_t scatter(std::uint32_t entry_block) {
    constexpr std::uint32_t kExtents = 200;
    const Result<std::vector<DataRun>> allocated = committer_->allocate_data(13);
    const std::vector<DataRun>* runs = allocated.value_or_null();
    if (runs == nullptr) {
      return 0;
    }
    FileRewrite file;
    file.icb = metadata_block(entry_block);
    file.information_length = std::uint64_t{kExtents} * kLogicalBlockSize;
    for (std::uint32_t index = 0; index < kExtents; ++index) {
      file.extents.push_back(
          FileExtent{.file_offset = std::uint64_t{index} * kLogicalBlockSize,
                     .length = kLogicalBlockSize,
                     .location = {.logical_block_number = runs->front().first_block + (2 * index),
                                  .partition_reference_number = fixture::kPhysicalReference},
                     .kind = ExtentKind::kRecorded});
    }
    CommitRequest request;
    request.files.push_back(std::move(file));
    return records(request) ? last_allocation(entry_block) : 0;
  }

  // Extended Attribute ICB を記録し、そのブロックを返す
  [[nodiscard]] std::uint32_t attach_attributes(std::uint32_t entry_block, char fill) {
    const std::vector<std::byte> value(3000, static_cast<std::byte>(fill));
    const Result<ExtendedAttributeSpaces> spaces = with_xattr({}, "user.big", std::span{value}, 0);
    if (spaces.value_or_null() == nullptr) {
      return 0;
    }
    CommitRequest request;
    request.entries.push_back(
        EntryRewrite{.icb = metadata_block(entry_block),
                     .owner = OwnerAttributes{.mode = 0644, .uid = 0, .gid = 0},
                     .times = fixture::fixed_times(),
                     .link_count = 1,
                     .attributes = {.embedded = std::nullopt, .icb = spaces.value_or_null()->icb}});
    return records(request) ? le32_of(read(entry_block), kAttributeIcbBlockOffset) : 0;
  }

 private:
  using Commands = std::vector<Command>;

  [[nodiscard]] static std::vector<Lba> reads_in(Commands::const_iterator begin,
                                                 Commands::const_iterator end) {
    std::vector<Lba> lbas;
    for (const Command& command : std::span(begin, end)) {
      if (command.opcode == kRead10Opcode) {
        lbas.push_back(command.lba);
      }
    }
    return lbas;
  }

  WritableVolume volume_;
  std::optional<MetadataCommitter> committer_;
  Commands commands_;
  std::uint64_t next_id_ = fixture::kNextUniqueId;
};

CommitRequest removing(const std::vector<std::uint32_t>& blocks) {
  CommitRequest request;
  request.removed.reserve(blocks.size());
  for (const std::uint32_t block : blocks) {
    request.removed.push_back(
        RemovedEntry{.icb = metadata_block(block), .is_directory = false, .released = {}});
  }
  return request;
}

// 内容が File Entry に収まらない数のエントリを持つディレクトリ
DirectoryRewrite large_directory(std::uint32_t block) {
  constexpr std::uint32_t kEntries = 60;
  std::vector<DirectoryRecord> entries;
  entries.reserve(kEntries);
  for (std::uint32_t index = 0; index < kEntries; ++index) {
    entries.push_back(fixture::record_of("link" + std::to_string(index),
                                         metadata_block(fixture::kInnerBlock),
                                         fixture::kInnerUniqueId, false));
  }
  return fixture::directory_rewrite(metadata_block(block), metadata_block(fixture::kRootBlock),
                                    std::move(entries));
}

CommitRequest rewriting(const std::vector<std::uint32_t>& directories) {
  CommitRequest request;
  request.directories.reserve(directories.size());
  for (const std::uint32_t block : directories) {
    request.directories.push_back(large_directory(block));
  }
  return request;
}

// TU-83-454
TEST(MetadataCommitterLoadTest, ReadsTheFileEntriesInTheOrderOfTheirAddresses) {
  // Given
  LoadDisc disc;
  ASSERT_TRUE(disc.is_ready());
  const std::vector<std::uint32_t> files = disc.create_apart(3);
  const std::uint32_t shares_an_ecc_block = fixture::kFileBlock;

  // When
  ASSERT_TRUE(disc.records(
      removing({files[2], fixture::kInnerBlock, files[0], shares_an_ecc_block, files[1]})));

  // Then
  EXPECT_EQ(disc.reads_before_opening(),
            (std::vector<Lba>{ecc_of(0), ecc_of(files[0]), ecc_of(files[1]), ecc_of(files[2])}));
}

// TU-83-455
TEST(MetadataCommitterLoadTest, ReadsTheContentsOfDirectoriesAfterEveryFileEntry) {
  // Given
  LoadDisc disc;
  ASSERT_TRUE(disc.is_ready());
  ASSERT_TRUE(disc.records(rewriting({fixture::kDirBlock})));
  ASSERT_NE(disc.create_file(), 0U);
  ASSERT_TRUE(disc.records(rewriting({fixture::kRootBlock})));
  const Lba dir_content = ecc_of(disc.last_allocation(fixture::kDirBlock));
  const Lba root_content = ecc_of(disc.last_allocation(fixture::kRootBlock));
  ASSERT_LT(dir_content, root_content);

  // When
  ASSERT_TRUE(disc.records(rewriting({fixture::kRootBlock, fixture::kDirBlock})));

  // Then
  EXPECT_EQ(disc.first_reads(3), (std::vector<Lba>{ecc_of(0), dir_content, root_content}));
}

// TU-83-456
TEST(MetadataCommitterLoadTest, SucceedsWhenOnlyTheReadOfTheWholeEccBlockFails) {
  // Given
  LoadDisc disc;
  ASSERT_TRUE(disc.is_ready());
  disc.volume().device().inject_read_error(ecc_of(0), SenseData{0x03, 0x11, 0x00});

  // When / Then
  EXPECT_TRUE(disc.records(rewriting({fixture::kDirBlock})));
}

// TU-83-461
TEST(MetadataCommitterLoadTest, ReadsTheOldAttributesBeforeOpeningTheVolume) {
  // Given
  LoadDisc disc;
  ASSERT_TRUE(disc.is_ready());
  const std::uint32_t old_icb = disc.attach_attributes(fixture::kFileBlock, 'a');
  ASSERT_NE(ecc_of(old_icb), ecc_of(fixture::kFileBlock));

  // When
  ASSERT_NE(disc.attach_attributes(fixture::kFileBlock, 'b'), 0U);

  // Then
  EXPECT_EQ(disc.first_reads(2), (std::vector<Lba>{ecc_of(0), ecc_of(old_icb)}));
  const std::vector<Lba> later = disc.reads_after_opening();
  EXPECT_TRUE(std::ranges::none_of(later, [old_icb](Lba lba) {
    return lba >= ecc_of(old_icb) && lba < ecc_of(old_icb) + kLogicalBlocksPerEccBlock;
  }));
}

// TU-83-462
TEST(MetadataCommitterLoadTest, ReadsTheAllocationExtentDescriptorsAfterEveryFileEntry) {
  // Given: 後ろの File Entry の Allocation Extent Descriptor が、前にある
  LoadDisc disc;
  ASSERT_TRUE(disc.is_ready());
  const std::vector<std::uint32_t> files = disc.create_apart(2);
  const std::uint32_t front = disc.scatter(files[1]);
  ASSERT_NE(disc.create_file(), 0U);
  const std::uint32_t back = disc.scatter(files[0]);
  ASSERT_NE(front, 0U);
  ASSERT_LT(front, back);

  // When
  ASSERT_TRUE(disc.records(removing({files[1], files[0]})));

  // Then
  EXPECT_EQ(disc.first_reads(4),
            (std::vector<Lba>{ecc_of(files[0]), ecc_of(files[1]), ecc_of(front), ecc_of(back)}));
}

// TU-83-463
TEST(MetadataCommitterLoadTest, ReadsTheAttributeIcbsAfterEveryFileEntry) {
  // Given: 後ろの File Entry の Extended Attribute ICB が、前にある
  LoadDisc disc;
  ASSERT_TRUE(disc.is_ready());
  const std::vector<std::uint32_t> files = disc.create_apart(2);
  const std::uint32_t front = disc.attach_attributes(files[1], 'a');
  ASSERT_NE(disc.create_file(), 0U);
  const std::uint32_t back = disc.attach_attributes(files[0], 'b');
  ASSERT_NE(front, 0U);
  ASSERT_LT(front, back);

  // When
  ASSERT_TRUE(disc.records(removing({files[1], files[0]})));

  // Then
  EXPECT_EQ(disc.first_reads(4),
            (std::vector<Lba>{ecc_of(files[0]), ecc_of(files[1]), ecc_of(front), ecc_of(back)}));
}

}  // namespace
}  // namespace rurifs
