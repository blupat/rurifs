#ifndef RURIFS_TESTS_SUPPORT_FIXTURE_SPACE_HARNESS_HPP
#define RURIFS_TESTS_SUPPORT_FIXTURE_SPACE_HARNESS_HPP

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "rurifs/fs/file_editor.hpp"
#include "rurifs/fs/namespace_editor.hpp"
#include "support/fixture/flush_harness.hpp"
#include "support/fixture/writable_volume.hpp"

// 空きを決めた数の ECC ブロックにした仮想 BD-RE
// の上に、編集と書き出しの部品を組み立てる支援コード。

namespace rurifs::fixture {

inline constexpr AllocationWindow kEverywhere{
    .first_block = 0, .end_block = 0xFFFFFFFF, .direction = AllocationDirection::kForward};
inline constexpr NewOwner kOwner{.mode = 0644, .uid = 0, .gid = 0, .umask = 0};
inline constexpr std::uint64_t kNoLimit = 1'000'000;
// 書き込みに使わせない ECC ブロックの数。
inline constexpr std::uint64_t kReserve = 67;

template <typename T>
bool succeeded(const Result<T>& result) {
  return result.error_if_failed() == nullptr;
}

inline void leave_free(FreeSpaceMap& map, std::uint64_t ecc_blocks) {
  const std::uint64_t free = map.free_ecc_blocks();
  if (free > ecc_blocks) {
    std::vector<DataRun> runs;
    static_cast<void>(
        map.allocate_scattered(static_cast<std::uint32_t>(free - ecc_blocks), kEverywhere, runs));
  }
}

// 使える空きを `usable` 個の ECC ブロックにした BD-RE の上の部品。
struct Spaced {
  explicit Spaced(std::uint64_t usable, std::uint64_t metadata_ecc_blocks = kNoLimit,
                  const Flusher::Config& config = Flusher::Config{})
      : volume(kRoomyDiscBlocks), mounted(prepared(volume)) {
    build(usable, metadata_ecc_blocks, config);
  }

  // 記録した内容をマウントし直し、使える空きを決め直す。
  [[nodiscard]] bool reopened(std::uint64_t usable, std::uint64_t metadata_ecc_blocks = kNoLimit) {
    mounted = volume.mount();
    if (!mounted.has_value()) {
      return false;
    }
    build(usable, metadata_ecc_blocks, Flusher::Config{});
    return true;
  }

  // 記録した内容をマウントし直し、余裕分も含めた空きを決め直す。
  [[nodiscard]] bool reopened_with(std::uint64_t free, std::uint64_t metadata_ecc_blocks,
                                   const Flusher::Config& config = Flusher::Config{}) {
    mounted = volume.mount();
    if (!mounted.has_value()) {
      return false;
    }
    leave_free(mounted->free_space->physical, free);
    build(free, metadata_ecc_blocks, config);
    return true;
  }

  void build(std::uint64_t usable, std::uint64_t metadata_ecc_blocks,
             const Flusher::Config& config) {
    names.reset();
    files.reset();
    harness.reset();
    const std::uint64_t next_unique_id = mounted->layout.integrity->next_unique_id;
    leave_free(mounted->free_space->physical, usable + kReserve);
    leave_free(mounted->free_space->metadata, metadata_ecc_blocks);
    harness = std::make_unique<Harness>(volume, std::move(*mounted), config, next_unique_id);
    files = std::make_unique<FileEditor>(harness->source, harness->dirty, harness->writer,
                                         harness->committer, harness->space, harness->fs,
                                         harness->statistics, 65536);
    names = std::make_unique<NamespaceEditor>(harness->source, harness->dirty, harness->writer,
                                              harness->space, harness->fs);
  }

  [[nodiscard]] std::uint64_t usable() const {
    return harness->space.free_blocks() / kLogicalBlocksPerEccBlock;
  }

  [[nodiscard]] Ino create(const std::string& name) const {
    const Result<InodeAttr> created = names->create(kRootIno, name, kOwner);
    const InodeAttr* attr = created.value_or_null();
    if (attr == nullptr) {
      return 0;
    }
    static_cast<void>(names->release(attr->ino));
    return attr->ino;
  }

  [[nodiscard]] Ino find(const std::string& name) const {
    const Snapshot now = harness->source.acquire();
    for (const DirEntry& entry : now.node(kRootIno)->children()) {
      if (entry.name == name) {
        return entry.ino;
      }
    }
    return 0;
  }

  [[nodiscard]] bool wrote(Ino ino, std::uint64_t offset, std::size_t length) const {
    return succeeded(harness->fs.write_file(ino, offset, pattern_of(length, 1)));
  }

  [[nodiscard]] bool reserved(Ino ino, std::uint64_t length) const {
    return succeeded(files->allocate(ino, FallocateMode::kReserve, 0, length));
  }

  [[nodiscard]] bool removed(const std::string& name) const {
    return succeeded(names->unlink(kRootIno, name));
  }

  [[nodiscard]] bool flushed() const { return succeeded(harness->flusher.finish()); }

  WritableVolume volume;
  std::optional<MountedVolume> mounted;
  std::unique_ptr<Harness> harness;
  std::unique_ptr<FileEditor> files;
  std::unique_ptr<NamespaceEditor> names;
};

}  // namespace rurifs::fixture

#endif  // RURIFS_TESTS_SUPPORT_FIXTURE_SPACE_HARNESS_HPP
