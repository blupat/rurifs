#include "rurifs/fuse/fuse_adapter.hpp"

#include <gtest/gtest.h>
#include <linux/falloc.h>
#include <sys/xattr.h>
#include <unistd.h>

#include <algorithm>
#include <bit>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "rurifs/block/block_cache.hpp"
#include "rurifs/block/retrying_block_reader.hpp"
#include "rurifs/common/logger.hpp"
#include "rurifs/common/statistics.hpp"
#include "rurifs/device/device_io_lock.hpp"
#include "rurifs/device/sense_data.hpp"
#include "rurifs/fs/attr_policy.hpp"
#include "rurifs/fs/metadata_tree.hpp"
#include "rurifs/fs/xattr_view.hpp"
#include "rurifs/fuse/errno_map.hpp"
#include "rurifs/udf/partition_mapper.hpp"
#include "rurifs/udf/xattr_mapper.hpp"
#include "rurifs/virtual_disc/image_optical_device.hpp"
#include "support/fixture/faulty_file_calls.hpp"
#include "support/fixture/flush_harness.hpp"
#include "support/fixture/space_harness.hpp"
#include "support/fixture/writable_volume.hpp"
#include "support/image/icb_builder.hpp"

namespace rurifs {
namespace {

// `req` を一切読み取らないため、非 null であれば何でもよい。
fuse_req_t fake_req() { return std::bit_cast<fuse_req_t>(std::uintptr_t{1}); }

class FakeReplySink final : public ReplySink {
 public:
  int calls = 0;
  std::optional<int> last_err;
  std::optional<fuse_entry_param> last_entry;
  std::optional<struct stat> last_attr;
  double last_attr_timeout = -1;
  std::optional<std::string> last_readlink;
  std::optional<fuse_file_info> last_open;
  std::optional<std::vector<char>> last_buf;
  std::optional<struct statvfs> last_statfs;
  std::optional<std::size_t> last_xattr_size;
  std::optional<off_t> last_lseek;
  bool none_called = false;
  std::optional<std::size_t> last_write;
  bool fail_open = false;

  // 応答は書き出しのスレッドから来ることがある。
  [[nodiscard]] bool wait_for_calls(int count) {
    std::unique_lock guard(lock_);
    return changed_.wait_for(guard, fixture::kReplyTimeout,
                             [this, count] { return calls >= count; });
  }

  [[nodiscard]] int calls_now() {
    const std::scoped_lock guard(lock_);
    return calls;
  }

  void err(fuse_req_t /*req*/, int errnum) override {
    const std::scoped_lock guard(lock_);
    last_err = errnum;
    ++calls;
    changed_.notify_all();
  }
  void entry(fuse_req_t /*req*/, const fuse_entry_param& value) override {
    const std::scoped_lock guard(lock_);
    last_entry = value;
    ++calls;
    changed_.notify_all();
  }
  void attr(fuse_req_t /*req*/, const struct stat& value, double timeout) override {
    const std::scoped_lock guard(lock_);
    last_attr = value;
    last_attr_timeout = timeout;
    ++calls;
    changed_.notify_all();
  }
  void readlink(fuse_req_t /*req*/, const std::string& target) override {
    const std::scoped_lock guard(lock_);
    last_readlink = target;
    ++calls;
    changed_.notify_all();
  }
  int open(fuse_req_t /*req*/, const fuse_file_info& fi) override {
    const std::scoped_lock guard(lock_);
    last_open = fi;
    ++calls;
    changed_.notify_all();
    return fail_open ? -1 : 0;
  }
  void buf(fuse_req_t /*req*/, std::span<const char> data) override {
    const std::scoped_lock guard(lock_);
    last_buf = std::vector<char>(data.begin(), data.end());
    ++calls;
    changed_.notify_all();
  }
  void statfs(fuse_req_t /*req*/, const struct statvfs& value) override {
    const std::scoped_lock guard(lock_);
    last_statfs = value;
    ++calls;
    changed_.notify_all();
  }
  void xattr_size(fuse_req_t /*req*/, std::size_t count) override {
    const std::scoped_lock guard(lock_);
    last_xattr_size = count;
    ++calls;
    changed_.notify_all();
  }
  void lseek(fuse_req_t /*req*/, off_t offset) override {
    const std::scoped_lock guard(lock_);
    last_lseek = offset;
    ++calls;
    changed_.notify_all();
  }
  void none(fuse_req_t /*req*/) override {
    const std::scoped_lock guard(lock_);
    none_called = true;
    ++calls;
    changed_.notify_all();
  }
  int create(fuse_req_t /*req*/, const fuse_entry_param& entry, const fuse_file_info& fi) override {
    const std::scoped_lock guard(lock_);
    last_entry = entry;
    last_open = fi;
    ++calls;
    changed_.notify_all();
    return fail_open ? -1 : 0;
  }
  void write(fuse_req_t /*req*/, std::size_t count) override {
    const std::scoped_lock guard(lock_);
    last_write = count;
    ++calls;
    changed_.notify_all();
  }

 private:
  std::mutex lock_;
  std::condition_variable changed_;
};

std::shared_ptr<const Node> make_node(Ino ino, FileKind kind, std::uint64_t size,
                                      FileContent content, std::uint64_t covered,
                                      std::vector<DirEntry> children) {
  const InodeAttr attr{.ino = ino,
                       .kind = kind,
                       .size = size,
                       .link_count = 1,
                       .mode = 0644,
                       .uid = 1000,
                       .gid = 1000,
                       .rdev = 0,
                       .blocks = 0,
                       .times = {}};
  return std::make_shared<const Node>(attr, std::move(children), std::move(content), covered, false,
                                      nullptr);
}

std::shared_ptr<const Node> make_dir(Ino ino, std::vector<DirEntry> children) {
  return make_node(ino, FileKind::kDirectory, 0, EmbeddedData{}, 0, std::move(children));
}

std::shared_ptr<const Node> make_file(Ino ino, EmbeddedData data) {
  const std::uint64_t size = data.size();
  return make_node(ino, FileKind::kRegular, size, std::move(data), size, {});
}

std::shared_ptr<const Node> make_symlink(Ino ino, SymlinkTarget target) {
  return make_node(ino, FileKind::kSymlink, 10, std::move(target), 10, {});
}

void append_le32(std::vector<std::byte>& out, std::uint32_t value) {
  for (std::size_t shift = 0; shift < 32; shift += 8) {
    out.push_back(static_cast<std::byte>((value >> shift) & 0xFFU));
  }
}

std::vector<std::byte> to_bytes(std::string_view text) {
  std::vector<std::byte> bytes;
  for (const char character : text) {
    bytes.push_back(static_cast<std::byte>(character));
  }
  return bytes;
}

std::vector<std::byte> ea_space_with_user_foo() {
  constexpr std::uint32_t kHeaderLocation = 40;
  const std::vector<std::byte> value = to_bytes("bar");
  std::vector<std::byte> use;
  append_le32(use, 8);  // "user.foo" の長さ
  append_le32(use, static_cast<std::uint32_t>(value.size()));
  const std::vector<std::byte> name_bytes = to_bytes("user.foo");
  use.insert(use.end(), name_bytes.begin(), name_bytes.end());
  use.insert(use.end(), value.begin(), value.end());
  const std::vector<std::byte> attribute =
      image::encode_implementation_use_attribute(kRurifsXattrIdentifier, use);

  std::vector<std::byte> space = image::build_extended_attribute_header(kHeaderLocation, 24, 0);
  space.insert(space.end(), attribute.begin(), attribute.end());
  return space;
}

DirEntry child(std::string name, Ino ino, FileKind kind) {
  return DirEntry{.name = std::move(name), .ino = ino, .kind = kind, .hidden = false};
}

std::shared_ptr<const MetadataTree> make_tree(std::vector<std::shared_ptr<const Node>> nodes) {
  std::unordered_map<Ino, std::shared_ptr<const Node>> map;
  for (const std::shared_ptr<const Node>& node : nodes) {
    map.emplace(node->attr().ino, node);
  }
  std::shared_ptr<const Node> root = nodes.front();
  return std::make_shared<const MetadataTree>(std::move(map), std::move(root));
}

std::shared_ptr<const MetadataTree> tree_with_an_xattr_file() {
  auto spaces = std::make_shared<ExtendedAttributeSpaces>();
  spaces->embedded = ea_space_with_user_foo();
  const InodeAttr attr{.ino = 4,
                       .kind = FileKind::kRegular,
                       .size = 0,
                       .link_count = 1,
                       .mode = 0644,
                       .uid = 1000,
                       .gid = 1000,
                       .rdev = 0,
                       .blocks = 0,
                       .times = {}};
  auto file = std::make_shared<const Node>(attr, std::vector<DirEntry>{}, EmbeddedData{}, 0, false,
                                           std::move(spaces));
  return make_tree({make_dir(1, {child("with_xattr", 4, FileKind::kRegular)}), file});
}

struct Harness {
  explicit Harness(std::shared_ptr<const MetadataTree> tree)
      : source(std::move(tree)),
        mapper(physical_partition()),
        cache_backing(),
        fs(source, cache_backing.cache, order, mapper, dirty, AttrPolicy{}, 0, 65536),
        adapter(fs, opts, logger, statistics, sink, nullptr, nullptr, nullptr, nullptr) {}

  static constexpr std::uint64_t kMediumBlocks = 512;

  static std::vector<PartitionEntry> physical_partition() {
    PartitionEntry entry;
    entry.reference_number = 0;
    entry.kind = PartitionMapKind::kPhysical;
    entry.starting_location = 0;
    entry.length_blocks = kMediumBlocks;
    return {entry};
  }

  struct CacheBacking {
    CacheBacking()
        : device(std::vector<std::byte>(kMediumBlocks * kLogicalBlockSize, std::byte{0})),
          lock(device, statistics, logger),
          reader(statistics, logger, RetryingBlockReader::Config{}, no_sleep),
          cache(lock, reader, statistics,
                BlockCache::Config{.limit_bytes = std::size_t{4} * 1024 * 1024,
                                   .medium_blocks = kMediumBlocks,
                                   .before_device_read = &BlockCache::no_barrier}) {}
    static void no_sleep(std::chrono::milliseconds /*duration*/) {}
    Statistics statistics;
    Logger logger;
    ImageOpticalDevice device;
    DeviceIoLock lock;
    RetryingBlockReader reader;
    BlockCache cache;
  };

  Statistics statistics;
  Logger logger;
  MountOptions opts;
  SnapshotSource source;
  PartitionMapper mapper;
  CacheBacking cache_backing;
  ReadOrder order;
  DirtyLayer dirty;
  FileSystem fs;
  FakeReplySink sink;
  FuseAdapter adapter;
};

std::shared_ptr<const MetadataTree> two_children_tree() {
  return make_tree({make_dir(1, {child("file.txt", 2, FileKind::kRegular),
                                 child("link", 3, FileKind::kSymlink)}),
                    make_file(2, EmbeddedData{std::byte{'h'}, std::byte{'i'}}),
                    make_symlink(3, SymlinkTarget{"/target"})});
}

// `two_children_tree()` はレギュラーファイルとシンボリックリンクしか持たないため、
// `do_readdir()` の d_type 出し分け（ディレクトリの True 側）はこちらで確かめる。
std::shared_ptr<const MetadataTree> tree_with_a_subdirectory() {
  return make_tree({make_dir(1, {child("subdir", 2, FileKind::kDirectory)}), make_dir(2, {})});
}

// ルートの子が、ツリーに存在しない ino を指す（壊れたディレクトリ FID を模す）。
// `readdirplus` の「個別のノード取得失敗は列挙全体を止めない」分岐を確かめる。
std::shared_ptr<const MetadataTree> tree_with_a_dangling_child() {
  return make_tree({make_dir(1, {child("ghost", 999, FileKind::kRegular)})});
}

// TU-54-01
TEST(FuseAdapterTest, LookupRepliesWithTheEntryWhenTheChildExists) {
  Harness harness(two_children_tree());

  harness.adapter.do_lookup(fake_req(), 1, "file.txt");

  ASSERT_TRUE(harness.sink.last_entry.has_value());
  EXPECT_EQ(harness.sink.last_entry->ino, 2U);
}

// TU-54-02
TEST(FuseAdapterTest, LookupRepliesWithAnErrorWhenTheChildIsMissing) {
  Harness harness(two_children_tree());

  harness.adapter.do_lookup(fake_req(), 1, "nope");

  ASSERT_TRUE(harness.sink.last_err.has_value());
  EXPECT_EQ(*harness.sink.last_err, to_errno(ErrorCode::kNotFound));
}

// TU-54-03
TEST(FuseAdapterTest, GetattrRepliesWithTheNodeAttributes) {
  Harness harness(two_children_tree());

  harness.adapter.do_getattr(fake_req(), 2);

  ASSERT_TRUE(harness.sink.last_attr.has_value());
  EXPECT_EQ(harness.sink.last_attr->st_ino, 2U);
  EXPECT_EQ(harness.sink.last_attr_timeout, harness.opts.attr_timeout_sec);
}

// TU-54-45
TEST(FuseAdapterTest, GetattrSplitsTimesBeforeTheEpochIntoANonNegativeSubsecond) {
  using std::chrono::milliseconds;
  const FileTime before_epoch = FileTime{} - milliseconds{500};
  const FileTime after_epoch =
      FileTime{} + std::chrono::seconds{1790413819} + std::chrono::microseconds{13285};
  const InodeAttr attr{.ino = 2,
                       .kind = FileKind::kRegular,
                       .size = 0,
                       .link_count = 1,
                       .mode = 0644,
                       .uid = 1000,
                       .gid = 1000,
                       .rdev = 0,
                       .blocks = 0,
                       .times = {.access = after_epoch,
                                 .modify = before_epoch,
                                 .attribute = before_epoch,
                                 .create = std::nullopt}};
  auto file = std::make_shared<const Node>(attr, std::vector<DirEntry>{}, EmbeddedData{}, 0, false,
                                           nullptr);
  Harness harness(make_tree({make_dir(1, {child("old", 2, FileKind::kRegular)}), file}));

  harness.adapter.do_getattr(fake_req(), 2);

  ASSERT_TRUE(harness.sink.last_attr.has_value());
  EXPECT_EQ(harness.sink.last_attr->st_mtim.tv_sec, -1);
  EXPECT_EQ(harness.sink.last_attr->st_mtim.tv_nsec, 500000000);
  EXPECT_EQ(harness.sink.last_attr->st_atim.tv_sec, 1790413819);
  EXPECT_EQ(harness.sink.last_attr->st_atim.tv_nsec, 13285000);
}

// TU-54-04
TEST(FuseAdapterTest, GetattrOnAMissingInodeRepliesWithAnError) {
  Harness harness(two_children_tree());

  harness.adapter.do_getattr(fake_req(), 99);

  ASSERT_TRUE(harness.sink.last_err.has_value());
  EXPECT_EQ(*harness.sink.last_err, to_errno(ErrorCode::kNotFound));
}

// TU-54-05
TEST(FuseAdapterTest, ReadlinkRepliesWithTheRestoredTarget) {
  Harness harness(two_children_tree());

  harness.adapter.do_readlink(fake_req(), 3);

  ASSERT_TRUE(harness.sink.last_readlink.has_value());
  EXPECT_EQ(*harness.sink.last_readlink, "/target");
}

// TU-54-06
TEST(FuseAdapterTest, ReadlinkOnARegularFileRepliesWithAnError) {
  Harness harness(two_children_tree());

  harness.adapter.do_readlink(fake_req(), 2);

  ASSERT_TRUE(harness.sink.last_err.has_value());
}

// TU-54-07
TEST(FuseAdapterTest, OpenRejectsAWriteFlagBeforeTouchingTheFileSystem) {
  Harness harness(two_children_tree());
  fuse_file_info fi{};
  fi.flags = O_WRONLY;

  harness.adapter.do_open(fake_req(), 2, fi);

  ASSERT_TRUE(harness.sink.last_err.has_value());
  EXPECT_EQ(*harness.sink.last_err, to_errno(ErrorCode::kReadOnly));
}

// TU-54-08
TEST(FuseAdapterTest, OpenSucceedsForAReadOnlyFlag) {
  Harness harness(two_children_tree());
  fuse_file_info fi{};
  fi.flags = O_RDONLY;

  harness.adapter.do_open(fake_req(), 2, fi);

  ASSERT_TRUE(harness.sink.last_open.has_value());
  harness.adapter.do_release(fake_req(), fixture::kFileIno, fi);
}

// TU-54-09
TEST(FuseAdapterTest, OpenOnAMissingInodeRepliesWithAnError) {
  Harness harness(two_children_tree());
  fuse_file_info fi{};
  fi.flags = O_RDONLY;

  harness.adapter.do_open(fake_req(), 99, fi);

  ASSERT_TRUE(harness.sink.last_err.has_value());
  EXPECT_EQ(*harness.sink.last_err, to_errno(ErrorCode::kNotFound));
}

// TU-54-10
TEST(FuseAdapterTest, ReadRepliesWithTheEmbeddedBytes) {
  Harness harness(two_children_tree());
  fuse_file_info fi{};

  harness.adapter.do_read(fake_req(), 2, 2, 0, fi);

  ASSERT_TRUE(harness.sink.last_buf.has_value());
  const std::vector<char> expected{'h', 'i'};
  EXPECT_EQ(*harness.sink.last_buf, expected);
}

// TU-54-11
TEST(FuseAdapterTest, ReadOnAMissingInodeRepliesWithAnError) {
  Harness harness(two_children_tree());
  fuse_file_info info{};

  harness.adapter.do_read(fake_req(), 99, 2, 0, info);

  ASSERT_TRUE(harness.sink.last_err.has_value());
  EXPECT_EQ(*harness.sink.last_err, to_errno(ErrorCode::kNotFound));
}

// TU-54-12
TEST(FuseAdapterTest, OpendirStoresASnapshotThatReaddirCanUse) {
  Harness harness(two_children_tree());
  fuse_file_info fi{};

  harness.adapter.do_opendir(fake_req(), fi);
  ASSERT_TRUE(harness.sink.last_open.has_value());

  harness.adapter.do_readdir(fake_req(), 1, 4096, 0, fi);
  ASSERT_TRUE(harness.sink.last_buf.has_value());
  EXPECT_FALSE(harness.sink.last_buf->empty());

  harness.adapter.do_releasedir(fake_req(), fi);
  EXPECT_EQ(harness.sink.last_err, 0);
}

// kernel が open 応答を受け取れなかった場合、releasedir は呼ばれない (F-20)。
// do_opendir() はその場で確保した Snapshot を解放するため、ここで releasedir
// を呼ばなくても（呼べなくても）リークしないことを、応答失敗の分岐を踏むことで
// 確かめる。`Snapshot` は `shared_ptr<const MetadataTree>` を持つため、
// `use_count()` で解放の有無を直接観測できる。
// TU-54-41
TEST(FuseAdapterTest, OpendirReleasesTheSnapshotItselfWhenTheOpenReplyFails) {
  const std::shared_ptr<const MetadataTree> tree = two_children_tree();
  Harness harness(tree);
  fuse_file_info fi{};
  harness.sink.fail_open = true;
  const long before = tree.use_count();

  harness.adapter.do_opendir(fake_req(), fi);

  EXPECT_TRUE(harness.sink.last_open.has_value());
  EXPECT_EQ(tree.use_count(), before);
  EXPECT_EQ(fi.fh, 0U);  // 解放済みポインタを保持しない
}

// TU-54-44
TEST(FuseAdapterTest, OpendirTransfersTheSnapshotOwnershipWhenTheOpenReplySucceeds) {
  const std::shared_ptr<const MetadataTree> tree = two_children_tree();
  Harness harness(tree);
  fuse_file_info fi{};
  const long before = tree.use_count();

  harness.adapter.do_opendir(fake_req(), fi);
  EXPECT_EQ(tree.use_count(), before + 1);

  harness.adapter.do_releasedir(fake_req(), fi);
  EXPECT_EQ(tree.use_count(), before);
}

// TU-54-13
TEST(FuseAdapterTest, ReaddirplusIncludesAttributesFromTheSameAttrPolicyPath) {
  Harness harness(two_children_tree());
  fuse_file_info fi{};
  harness.adapter.do_opendir(fake_req(), fi);

  harness.adapter.do_readdirplus(fake_req(), 1, 4096, 0, fi);

  ASSERT_TRUE(harness.sink.last_buf.has_value());
  EXPECT_FALSE(harness.sink.last_buf->empty());
  harness.adapter.do_releasedir(fake_req(), fi);
}

// TU-54-14
TEST(FuseAdapterTest, ReaddirOnAMissingInodeRepliesWithAnError) {
  Harness harness(two_children_tree());
  fuse_file_info info{};
  harness.adapter.do_opendir(fake_req(), info);

  harness.adapter.do_readdir(fake_req(), 99, 4096, 0, info);

  ASSERT_TRUE(harness.sink.last_err.has_value());
  EXPECT_EQ(*harness.sink.last_err, to_errno(ErrorCode::kNotFound));
  harness.adapter.do_releasedir(fake_req(), info);
}

// TU-54-15
TEST(FuseAdapterTest, ReaddirStopsAddingEntriesWhenTheBufferIsTooSmall) {
  Harness harness(two_children_tree());
  fuse_file_info info{};
  harness.adapter.do_opendir(fake_req(), info);

  // 1 バイトではどの名前も収まらない。最初のエントリで打ち切られる。
  harness.adapter.do_readdir(fake_req(), 1, 1, 0, info);

  ASSERT_TRUE(harness.sink.last_buf.has_value());
  EXPECT_TRUE(harness.sink.last_buf->empty());
  harness.adapter.do_releasedir(fake_req(), info);
}

// TU-54-36
TEST(FuseAdapterTest, ReaddirMarksADirectoryChildWithTheDirectoryBit) {
  Harness harness(tree_with_a_subdirectory());
  fuse_file_info info{};
  harness.adapter.do_opendir(fake_req(), info);

  harness.adapter.do_readdir(fake_req(), 1, 4096, 0, info);

  ASSERT_TRUE(harness.sink.last_buf.has_value());
  EXPECT_FALSE(harness.sink.last_buf->empty());
  harness.adapter.do_releasedir(fake_req(), info);
}

// TU-54-16
TEST(FuseAdapterTest, ReaddirplusOnAMissingInodeRepliesWithAnError) {
  Harness harness(two_children_tree());
  fuse_file_info info{};
  harness.adapter.do_opendir(fake_req(), info);

  harness.adapter.do_readdirplus(fake_req(), 99, 4096, 0, info);

  ASSERT_TRUE(harness.sink.last_err.has_value());
  EXPECT_EQ(*harness.sink.last_err, to_errno(ErrorCode::kNotFound));
  harness.adapter.do_releasedir(fake_req(), info);
}

// TU-54-17
TEST(FuseAdapterTest, ReaddirplusStopsAddingEntriesWhenTheBufferIsTooSmall) {
  Harness harness(two_children_tree());
  fuse_file_info info{};
  harness.adapter.do_opendir(fake_req(), info);

  harness.adapter.do_readdirplus(fake_req(), 1, 1, 0, info);

  ASSERT_TRUE(harness.sink.last_buf.has_value());
  EXPECT_TRUE(harness.sink.last_buf->empty());
  harness.adapter.do_releasedir(fake_req(), info);
}

// TU-54-18
TEST(FuseAdapterTest, ReaddirplusSkipsAChildWhoseAttributesCannotBeRead) {
  Harness harness(tree_with_a_dangling_child());
  fuse_file_info info{};
  harness.adapter.do_opendir(fake_req(), info);

  harness.adapter.do_readdirplus(fake_req(), 1, 4096, 0, info);

  // 壊れた子は読み飛ばされ、列挙全体は失敗しない。
  ASSERT_TRUE(harness.sink.last_buf.has_value());
  EXPECT_TRUE(harness.sink.last_buf->empty());
  harness.adapter.do_releasedir(fake_req(), info);
}

// TU-54-19
TEST(FuseAdapterTest, StatfsRepliesWithTheVolumeCapacity) {
  Harness harness(two_children_tree());

  harness.adapter.do_statfs(fake_req());

  ASSERT_TRUE(harness.sink.last_statfs.has_value());
}

// TU-54-20
TEST(FuseAdapterTest, GetxattrOnANodeWithoutExtendedAttributesRepliesWithNoXattr) {
  Harness harness(two_children_tree());
  const Caller caller{.uid = 0, .gid = 0, .has_cap_sys_admin = false};

  harness.adapter.do_getxattr(fake_req(), 2, "user.foo", 64, caller);

  ASSERT_TRUE(harness.sink.last_err.has_value());
  EXPECT_EQ(*harness.sink.last_err, to_errno(ErrorCode::kNoXattr));
}

// TU-54-21
TEST(FuseAdapterTest, ListxattrOnANodeWithoutExtendedAttributesRepliesWithSizeZero) {
  Harness harness(two_children_tree());
  const Caller caller{.uid = 0, .gid = 0, .has_cap_sys_admin = false};

  harness.adapter.do_listxattr(fake_req(), 2, 0, caller);

  ASSERT_TRUE(harness.sink.last_xattr_size.has_value());
  EXPECT_EQ(*harness.sink.last_xattr_size, 0U);
}

// TU-54-22
TEST(FuseAdapterTest, ListxattrOnAMissingInodeRepliesWithAnError) {
  Harness harness(two_children_tree());
  const Caller caller{.uid = 0, .gid = 0, .has_cap_sys_admin = false};

  harness.adapter.do_listxattr(fake_req(), 99, 0, caller);

  ASSERT_TRUE(harness.sink.last_err.has_value());
  EXPECT_EQ(*harness.sink.last_err, to_errno(ErrorCode::kNotFound));
}

// TU-54-23
TEST(FuseAdapterTest, ListxattrRepliesWithTheNameListWhenTheBufferIsLargeEnough) {
  Harness harness(tree_with_an_xattr_file());
  const Caller caller{.uid = 0, .gid = 0, .has_cap_sys_admin = false};

  harness.adapter.do_listxattr(fake_req(), 4, 64, caller);

  ASSERT_TRUE(harness.sink.last_buf.has_value());
  const std::vector<char> expected{'u', 's', 'e', 'r', '.', 'f', 'o', 'o', '\0'};
  EXPECT_EQ(*harness.sink.last_buf, expected);
}

// TU-54-24
TEST(FuseAdapterTest, ListxattrRepliesWithAnErrorWhenTheBufferIsTooSmall) {
  Harness harness(tree_with_an_xattr_file());
  const Caller caller{.uid = 0, .gid = 0, .has_cap_sys_admin = false};

  harness.adapter.do_listxattr(fake_req(), 4, 1, caller);

  ASSERT_TRUE(harness.sink.last_err.has_value());
  EXPECT_EQ(*harness.sink.last_err, to_errno(ErrorCode::kBufferTooSmall));
}

// TU-54-25
TEST(FuseAdapterTest, GetxattrOnAMissingInodeRepliesWithAnError) {
  Harness harness(two_children_tree());
  const Caller caller{.uid = 0, .gid = 0, .has_cap_sys_admin = false};

  harness.adapter.do_getxattr(fake_req(), 99, "user.foo", 64, caller);

  ASSERT_TRUE(harness.sink.last_err.has_value());
  EXPECT_EQ(*harness.sink.last_err, to_errno(ErrorCode::kNotFound));
}

// TU-54-26
TEST(FuseAdapterTest, GetxattrRepliesWithTheValueWhenTheBufferIsLargeEnough) {
  Harness harness(tree_with_an_xattr_file());
  const Caller caller{.uid = 0, .gid = 0, .has_cap_sys_admin = false};

  harness.adapter.do_getxattr(fake_req(), 4, "user.foo", 64, caller);

  ASSERT_TRUE(harness.sink.last_buf.has_value());
  const std::vector<char> expected{'b', 'a', 'r'};
  EXPECT_EQ(*harness.sink.last_buf, expected);
}

// TU-54-27
TEST(FuseAdapterTest, GetxattrRepliesWithTheRequiredSizeWhenTheBufferIsEmpty) {
  Harness harness(tree_with_an_xattr_file());
  const Caller caller{.uid = 0, .gid = 0, .has_cap_sys_admin = false};

  harness.adapter.do_getxattr(fake_req(), 4, "user.foo", 0, caller);

  ASSERT_TRUE(harness.sink.last_xattr_size.has_value());
  EXPECT_EQ(*harness.sink.last_xattr_size, 3U);
}

// TU-54-28
TEST(FuseAdapterTest, GetxattrWithAnEmptyBufferRepliesWithAnErrorForAnUnknownName) {
  Harness harness(tree_with_an_xattr_file());
  const Caller caller{.uid = 0, .gid = 0, .has_cap_sys_admin = false};

  harness.adapter.do_getxattr(fake_req(), 4, "user.bar", 0, caller);

  ASSERT_TRUE(harness.sink.last_err.has_value());
  EXPECT_EQ(*harness.sink.last_err, to_errno(ErrorCode::kNoXattr));
}

// TU-54-29
TEST(FuseAdapterTest, LseekReturnsTheGivenOffsetWhenAlreadyOnData) {
  Harness harness(two_children_tree());
  fuse_file_info fi{};

  harness.adapter.do_lseek(fake_req(), 2, 0, SEEK_DATA, fi);

  ASSERT_TRUE(harness.sink.last_lseek.has_value());
  EXPECT_EQ(*harness.sink.last_lseek, 0);
}

// TU-54-37
TEST(FuseAdapterTest, LseekReturnsTheFileSizeWhenSeekingTheNextHole) {
  Harness harness(two_children_tree());
  fuse_file_info fi{};

  harness.adapter.do_lseek(fake_req(), 2, 0, SEEK_HOLE, fi);

  ASSERT_TRUE(harness.sink.last_lseek.has_value());
  EXPECT_EQ(*harness.sink.last_lseek, 2);
}

// TU-54-30
TEST(FuseAdapterTest, LseekOnAMissingInodeRepliesWithAnError) {
  Harness harness(two_children_tree());
  fuse_file_info fi{};

  harness.adapter.do_lseek(fake_req(), 99, 0, SEEK_DATA, fi);

  ASSERT_TRUE(harness.sink.last_err.has_value());
  EXPECT_EQ(*harness.sink.last_err, to_errno(ErrorCode::kNotFound));
}

// TU-54-126
TEST(FuseAdapterTest, RejectsANegativeLseekOffsetBeforeLookingUpTheInode) {
  Harness harness(two_children_tree());
  const fuse_file_info info{};

  harness.adapter.do_lseek(fake_req(), 99, -1, SEEK_DATA, info);

  EXPECT_EQ(harness.sink.last_err, to_errno(ErrorCode::kNoDataAtOffset));
}

// TU-54-127
TEST(FuseAdapterTest, RepliesWithEioToANegativeLseekOffsetAfterAMediumChange) {
  Harness harness(two_children_tree());
  harness.cache_backing.lock.medium().report_change();
  const fuse_file_info info{};

  harness.adapter.do_lseek(fake_req(), 2, -1, SEEK_DATA, info);

  EXPECT_EQ(harness.sink.last_err, to_errno(ErrorCode::kMediaChanged));
}

// TU-54-31
TEST(FuseAdapterTest, ForgetRepliesWithNone) {
  Harness harness(two_children_tree());

  harness.adapter.do_forget(fake_req());

  EXPECT_TRUE(harness.sink.none_called);
}

// TU-54-32
TEST(FuseAdapterTest, FlushRepliesWithSuccess) {
  Harness harness(two_children_tree());

  harness.adapter.do_flush(fake_req());

  EXPECT_EQ(harness.sink.last_err, 0);
}

// TU-54-33
TEST(FuseAdapterTest, ReleaseRepliesWithSuccess) {
  Harness harness(two_children_tree());

  const fuse_file_info fi{};

  harness.adapter.do_release(fake_req(), fixture::kFileIno, fi);

  EXPECT_EQ(harness.sink.last_err, 0);
}

// TU-54-34
TEST(FuseAdapterTest, FsyncRepliesWithSuccess) {
  Harness harness(two_children_tree());

  harness.adapter.do_fsync(fake_req(), 2);

  EXPECT_EQ(harness.sink.last_err, 0);
}

// TU-54-35
TEST(FuseAdapterTest, ReplyReadonlyRepliesWithErofs) {
  Harness harness(two_children_tree());

  harness.adapter.reply_readonly(fake_req());

  ASSERT_TRUE(harness.sink.last_err.has_value());
  EXPECT_EQ(*harness.sink.last_err, to_errno(ErrorCode::kReadOnly));
}

// TU-53-01
TEST(ParseCapSysAdminTest, ReturnsTrueWhenTheBitIsSet) {
  std::istringstream status("Name:\tbash\nCapEff:\t0000000000200000\n");

  EXPECT_TRUE(parse_cap_sys_admin(status));
}

// TU-53-02
TEST(ParseCapSysAdminTest, ReturnsFalseWhenTheBitIsClear) {
  std::istringstream status("Name:\tbash\nCapEff:\t0000000000000000\n");

  EXPECT_FALSE(parse_cap_sys_admin(status));
}

// TU-53-03
TEST(ParseCapSysAdminTest, ReturnsFalseWhenTheLineIsMissing) {
  std::istringstream status("Name:\tbash\n");

  EXPECT_FALSE(parse_cap_sys_admin(status));
}

// TU-53-04
TEST(ParseCapSysAdminTest, ReturnsFalseForAnEmptyStream) {
  std::istringstream status("");

  EXPECT_FALSE(parse_cap_sys_admin(status));
}

// TU-53-05
TEST(ParseCapSysAdminTest, ReturnsTrueWhenEveryBitIsSet) {
  std::istringstream status("CapEff:\tffffffffffffffff\n");

  EXPECT_TRUE(parse_cap_sys_admin(status));
}

// TU-53-06
TEST(ParseCapSysAdminTest, ReturnsFalseWhenTheValueIsNotHexadecimal) {
  std::istringstream status("CapEff:\tnothex\n");

  EXPECT_FALSE(parse_cap_sys_admin(status));
}

// TU-53-07
TEST(HasCapSysAdminTest, ReadsTheCallingProcessOwnStatusWithoutCrashing) {
  // 値そのものはテスト実行環境の権限次第で変わるため、クラッシュせず
  // 呼び出せることだけを確かめる (実 /proc に依存するため詳細は
  // parse_cap_sys_admin() 側で検証済み)。
  static_cast<void>(has_cap_sys_admin(getpid()));
}

// TU-53-08
TEST(HasCapSysAdminTest, ReturnsFalseForANonexistentProcess) {
  EXPECT_FALSE(has_cap_sys_admin(static_cast<pid_t>(-1)));
}

// TU-54-38
TEST(NegotiateWantTest, ReturnsAllRequestedBitsWhenAllAreCapable) {
  constexpr unsigned kExpectedWanted =
      FUSE_CAP_EXPORT_SUPPORT | FUSE_CAP_READDIRPLUS | FUSE_CAP_READDIRPLUS_AUTO |
      FUSE_CAP_PARALLEL_DIROPS | FUSE_CAP_ASYNC_READ | FUSE_CAP_POSIX_ACL | FUSE_CAP_DONT_MASK;
  EXPECT_EQ(negotiate_want(~0U), kExpectedWanted);
}

// TU-54-39
TEST(NegotiateWantTest, NeverExceedsTheCapableBits) {
  const unsigned capable = FUSE_CAP_EXPORT_SUPPORT | FUSE_CAP_ASYNC_READ;
  const unsigned want = negotiate_want(capable);
  EXPECT_EQ(want & ~capable, 0U);
  EXPECT_EQ(want, capable);
}

// TU-54-40
TEST(NegotiateWantTest, ReturnsZeroWhenNothingIsCapable) { EXPECT_EQ(negotiate_want(0U), 0U); }

// TU-54-42
TEST(ConfigureConnectionTest, SetsWantAndMaxWriteFromCapable) {
  constexpr unsigned kExpectedWanted =
      FUSE_CAP_EXPORT_SUPPORT | FUSE_CAP_READDIRPLUS | FUSE_CAP_READDIRPLUS_AUTO |
      FUSE_CAP_PARALLEL_DIROPS | FUSE_CAP_ASYNC_READ | FUSE_CAP_POSIX_ACL | FUSE_CAP_DONT_MASK;
  fuse_conn_info conn{};
  conn.capable = ~0U;

  configure_connection(conn);

  EXPECT_EQ(conn.want, kExpectedWanted);
  EXPECT_EQ(conn.max_write, kEccBlockSize);
}

// `fuse_conn_info conn{}` をゼロ初期化する SetsWantAndMaxWriteFromCapable では
// `|=` から `=` への退行を検知できないため、別ケースとして分離する。
// TU-54-43
TEST(ConfigureConnectionTest, PreservesExistingWantBitsNotInTheRequestedSet) {
  constexpr unsigned kExpectedWanted =
      FUSE_CAP_EXPORT_SUPPORT | FUSE_CAP_READDIRPLUS | FUSE_CAP_READDIRPLUS_AUTO |
      FUSE_CAP_PARALLEL_DIROPS | FUSE_CAP_ASYNC_READ | FUSE_CAP_POSIX_ACL | FUSE_CAP_DONT_MASK;
  fuse_conn_info conn{};
  conn.capable = ~0U;
  conn.want = FUSE_CAP_POSIX_LOCKS;

  configure_connection(conn);

  EXPECT_EQ(conn.want, kExpectedWanted | FUSE_CAP_POSIX_LOCKS);
}

// TU-54-89
TEST(ConfigureConnectionTest, DropsTheAtomicOpenTruncation) {
  fuse_conn_info conn{};
  conn.capable = ~0U;
  conn.want = FUSE_CAP_ATOMIC_O_TRUNC;  // libfuse が init 前に入れた既定値を模す

  configure_connection(conn);

  EXPECT_EQ(conn.want & FUSE_CAP_ATOMIC_O_TRUNC, 0U);
}

// TU-54-109
TEST(ConfigureConnectionTest, DropsTheSpliceRead) {
  fuse_conn_info conn{};
  conn.capable = ~0U;
  conn.want = FUSE_CAP_SPLICE_READ;  // libfuse が write_buf を見て init 前に入れた既定値を模す

  configure_connection(conn);

  EXPECT_EQ(conn.want & FUSE_CAP_SPLICE_READ, 0U);
}

// TU-54-46
TEST(FuseAdapterTest, OpenGivesTheHandleReadAheadStateThatReleaseFrees) {
  Harness harness(two_children_tree());
  fuse_file_info fi{};
  fi.flags = O_RDONLY;

  harness.adapter.do_open(fake_req(), 2, fi);
  const std::uint64_t handle = fi.fh;
  harness.adapter.do_release(fake_req(), fixture::kFileIno, fi);

  EXPECT_NE(handle, 0U);
  EXPECT_EQ(harness.sink.last_err, 0);
}

// TU-54-47
TEST(FuseAdapterTest, OpenFreesTheReadAheadStateWhenTheOpenReplyFails) {
  Harness harness(two_children_tree());
  fuse_file_info fi{};
  fi.flags = O_RDONLY;
  harness.sink.fail_open = true;

  harness.adapter.do_open(fake_req(), 2, fi);

  EXPECT_TRUE(harness.sink.last_open.has_value());
  EXPECT_EQ(fi.fh, 0U);
}

// TU-54-48
TEST(FuseAdapterTest, ReadsAheadAfterSequentialReadsThroughTheHandle) {
  constexpr std::uint64_t kSize = std::uint64_t{8} * kEccBlockSize;
  FileExtent extent;
  extent.file_offset = 0;
  extent.length = kSize;
  extent.location = LogicalBlockAddress{.logical_block_number = 0, .partition_reference_number = 0};
  extent.kind = ExtentKind::kRecorded;
  Harness harness(make_tree(
      {make_dir(1, {child("big", 5, FileKind::kRegular)}),
       make_node(5, FileKind::kRegular, kSize, std::vector<FileExtent>{extent}, kSize, {})}));
  fuse_file_info fi{};
  fi.flags = O_RDONLY;
  harness.adapter.do_open(fake_req(), 5, fi);

  harness.adapter.do_read(fake_req(), 5, kEccBlockSize, 0, fi);
  harness.adapter.do_read(fake_req(), 5, kEccBlockSize, static_cast<off_t>(kEccBlockSize), fi);
  const std::uint64_t prefetched = harness.cache_backing.cache.statistics().prefetched;
  harness.adapter.do_release(fake_req(), fixture::kFileIno, fi);

  EXPECT_EQ(prefetched, ReadAhead::kInitialWindow / kEccBlockSize);
}

// TU-54-49
TEST(FuseAdapterTest, LogsAnErrorWhenAReadFailsWithEio) {
  constexpr std::uint64_t kSize = kEccBlockSize;
  FileExtent extent;
  extent.file_offset = 0;
  extent.length = kSize;
  extent.location = LogicalBlockAddress{
      .logical_block_number = static_cast<std::uint32_t>(Harness::kMediumBlocks),
      .partition_reference_number = 0};
  extent.kind = ExtentKind::kRecorded;
  Harness harness(make_tree(
      {make_dir(1, {child("outside", 5, FileKind::kRegular)}),
       make_node(5, FileKind::kRegular, kSize, std::vector<FileExtent>{extent}, kSize, {})}));
  auto sink = std::make_unique<MemorySink>(16);
  const MemorySink& records = *sink;
  harness.logger.add_sink(std::move(sink));
  fuse_file_info fi{};

  harness.adapter.do_read(fake_req(), 5, kEccBlockSize, 0, fi);

  ASSERT_TRUE(harness.sink.last_err.has_value());
  EXPECT_EQ(*harness.sink.last_err, EIO);
  EXPECT_EQ(
      std::ranges::count_if(records.records(),
                            [](const std::string& record) { return record.starts_with("ERROR"); }),
      1);
}

// TU-54-50
TEST(FuseAdapterTest, LogsTheLbaWhenADeviceReadFails) {
  constexpr std::uint64_t kSize = kEccBlockSize;
  constexpr Lba kFailingLba = 32;
  FileExtent extent;
  extent.file_offset = 0;
  extent.length = kSize;
  extent.location =
      LogicalBlockAddress{.logical_block_number = kFailingLba, .partition_reference_number = 0};
  extent.kind = ExtentKind::kRecorded;
  Harness harness(make_tree(
      {make_dir(1, {child("broken", 5, FileKind::kRegular)}),
       make_node(5, FileKind::kRegular, kSize, std::vector<FileExtent>{extent}, kSize, {})}));
  harness.cache_backing.device.add_injection_rule(InjectionRule{
      .opcode = std::nullopt,
      .lba = kFailingLba,
      .skip_count = 0,
      .fire_count = 0,
      .sense = SenseData{.sense_key = kSenseKeyMediumError, .asc = 0x11, .ascq = 0x00}});
  auto sink = std::make_unique<MemorySink>(16);
  const MemorySink& records = *sink;
  harness.logger.add_sink(std::move(sink));
  fuse_file_info fi{};

  harness.adapter.do_read(fake_req(), 5, kEccBlockSize, 0, fi);

  ASSERT_TRUE(harness.sink.last_err.has_value());
  EXPECT_EQ(*harness.sink.last_err, EIO);
  EXPECT_EQ(std::ranges::count_if(records.records(),
                                  [](const std::string& record) {
                                    return record.starts_with("ERROR") &&
                                           record.find("lba=" + std::to_string(kFailingLba)) !=
                                               std::string::npos;
                                  }),
            1);
}

// TU-54-51
TEST(FuseAdapterTest, RepliesWithEioToContentRequestsAfterAMediumChange) {
  Harness harness(two_children_tree());
  harness.cache_backing.lock.medium().report_change();
  fuse_file_info info{};
  const int eio = to_errno(ErrorCode::kMediaChanged);

  harness.adapter.do_lookup(fake_req(), 1, "file.txt");
  EXPECT_EQ(harness.sink.last_err, eio);
  harness.sink.last_err.reset();
  harness.adapter.do_getattr(fake_req(), 2);
  EXPECT_EQ(harness.sink.last_err, eio);
  harness.sink.last_err.reset();
  harness.adapter.do_readlink(fake_req(), 3);
  EXPECT_EQ(harness.sink.last_err, eio);
  harness.sink.last_err.reset();
  harness.adapter.do_open(fake_req(), 2, info);
  EXPECT_EQ(harness.sink.last_err, eio);
  harness.sink.last_err.reset();
  harness.adapter.do_read(fake_req(), 2, 2, 0, info);
  EXPECT_EQ(harness.sink.last_err, eio);
  harness.sink.last_err.reset();
  harness.adapter.do_opendir(fake_req(), info);
  EXPECT_EQ(harness.sink.last_err, eio);
  harness.sink.last_err.reset();
  harness.adapter.do_readdir(fake_req(), 1, 4096, 0, info);
  EXPECT_EQ(harness.sink.last_err, eio);
  harness.sink.last_err.reset();
  harness.adapter.do_readdirplus(fake_req(), 1, 4096, 0, info);
  EXPECT_EQ(harness.sink.last_err, eio);
  harness.sink.last_err.reset();
  harness.adapter.do_getxattr(fake_req(), 2, "user.name", 0, Caller{});
  EXPECT_EQ(harness.sink.last_err, eio);
  harness.sink.last_err.reset();
  harness.adapter.do_listxattr(fake_req(), 2, 0, Caller{});
  EXPECT_EQ(harness.sink.last_err, eio);
  harness.sink.last_err.reset();
  harness.adapter.do_lseek(fake_req(), 2, 0, SEEK_DATA, info);
  EXPECT_EQ(harness.sink.last_err, eio);
  EXPECT_FALSE(harness.sink.last_open.has_value());
}

// TU-54-52
TEST(FuseAdapterTest, KeepsRepliesThatReturnNoContentAfterAMediumChange) {
  Harness harness(two_children_tree());
  harness.cache_backing.lock.medium().report_change();
  const fuse_file_info info{};

  harness.adapter.do_statfs(fake_req());
  EXPECT_TRUE(harness.sink.last_statfs.has_value());
  harness.adapter.do_release(fake_req(), fixture::kFileIno, info);
  EXPECT_EQ(harness.sink.last_err, 0);
  harness.sink.last_err.reset();
  harness.adapter.do_releasedir(fake_req(), info);
  EXPECT_EQ(harness.sink.last_err, 0);
  harness.sink.last_err.reset();
  harness.adapter.do_flush(fake_req());
  EXPECT_EQ(harness.sink.last_err, 0);
  harness.sink.last_err.reset();
  harness.adapter.do_fsync(fake_req(), 2);
  EXPECT_EQ(harness.sink.last_err, 0);
  harness.adapter.do_forget(fake_req());
  EXPECT_TRUE(harness.sink.none_called);
}

// TU-54-53
TEST(FuseAdapterTest, InitLogsEveryRequestedCapabilityWhenTheKernelOffersAll) {
  Harness harness(two_children_tree());
  auto sink = std::make_unique<MemorySink>(16);
  const MemorySink& records = *sink;
  harness.logger.add_sink(std::move(sink));
  fuse_conn_info conn{};
  conn.capable = ~0U;

  harness.adapter.do_init(conn);

  ASSERT_EQ(records.records().size(), 1U);
  std::string line = records.records()[0];
  EXPECT_TRUE(line.starts_with("INFO"));
  // FUSE_CAP_READDIRPLUS は FUSE_CAP_READDIRPLUS_AUTO の部分文字列なので、語の単位で照合する
  std::ranges::replace(line, ';', ' ');
  std::istringstream words_in{line};
  std::vector<std::string> words;
  std::string word;
  while (words_in >> word) {
    words.push_back(word);
  }
  for (const char* name :
       {"FUSE_CAP_EXPORT_SUPPORT", "FUSE_CAP_READDIRPLUS", "FUSE_CAP_READDIRPLUS_AUTO",
        "FUSE_CAP_PARALLEL_DIROPS", "FUSE_CAP_ASYNC_READ"}) {
    EXPECT_NE(std::ranges::find(words, name), words.end()) << name;
  }
}

// TU-54-54
TEST(FuseAdapterTest, InitListsACapabilityTheKernelLacksAfterNotSupported) {
  Harness harness(two_children_tree());
  auto sink = std::make_unique<MemorySink>(16);
  const MemorySink& records = *sink;
  harness.logger.add_sink(std::move(sink));
  fuse_conn_info conn{};
  conn.capable = ~0U & ~static_cast<unsigned>(FUSE_CAP_ASYNC_READ);

  harness.adapter.do_init(conn);

  ASSERT_EQ(records.records().size(), 1U);
  const std::string& line = records.records()[0];
  const std::size_t marker = line.find("not supported:");
  ASSERT_NE(marker, std::string::npos);
  const std::size_t lacking = line.find("FUSE_CAP_ASYNC_READ");
  ASSERT_NE(lacking, std::string::npos);
  EXPECT_GT(lacking, marker);
  EXPECT_LT(line.find("FUSE_CAP_EXPORT_SUPPORT"), marker);
}

// TU-54-55
TEST(FuseAdapterTest, InitLogsOneLineWhenTheKernelOffersNothing) {
  Harness harness(two_children_tree());
  auto sink = std::make_unique<MemorySink>(16);
  const MemorySink& records = *sink;
  harness.logger.add_sink(std::move(sink));
  fuse_conn_info conn{};

  harness.adapter.do_init(conn);

  ASSERT_EQ(records.records().size(), 1U);
  EXPECT_TRUE(records.records()[0].starts_with("INFO"));
}

// TU-54-56
TEST(FuseAdapterTest, InitLogsNothingWhenInfoIsDisabled) {
  Harness harness(two_children_tree());
  auto sink = std::make_unique<MemorySink>(16);
  const MemorySink& records = *sink;
  harness.logger.add_sink(std::move(sink));
  harness.logger.set_level(LogLevel::kWarn);
  fuse_conn_info conn{};
  conn.capable = ~0U;

  harness.adapter.do_init(conn);

  EXPECT_TRUE(records.records().empty());
}

class CountingRecordSink final : public RecordSink {
 public:
  explicit CountingRecordSink(int& count) : count_(count) {}

  [[nodiscard]] Result<void> recorded(Lba /*start*/, std::span<const std::byte> /*data*/,
                                      const MediaProfile& /*media*/) override {
    ++count_;
    return {};
  }

 private:
  int& count_;
};

struct WriteHarness {
  WriteHarness(fixture::WritableVolume& volume, fixture::MountedVolume mounted,
               Flusher::Config config = Flusher::Config{})
      : flush(volume, std::move(mounted), config),
        editor(flush.source, flush.dirty, flush.writer, flush.committer, flush.space, flush.fs,
               statistics, config.max_extents),
        namespaces(flush.source, flush.dirty, flush.writer, flush.space, flush.fs),
        xattrs(flush.source, flush.writer, flush.space, logger),
        adapter(flush.fs, opts, logger, statistics, sink, &flush.flusher, &editor, &namespaces,
                &xattrs) {}

  [[nodiscard]] fuse_file_info opened_with(int flags) {
    fuse_file_info info{};
    info.flags = flags;
    adapter.do_open(fake_req(), fixture::kFileIno, info);
    return info;
  }

  // 書き出しのスレッドが応答に使うので、書き出しより後に壊す。
  FakeReplySink sink;
  fixture::Harness flush;
  MountOptions opts;
  Logger logger;
  Statistics statistics;
  FileEditor editor;
  NamespaceEditor namespaces;
  XattrEditor xattrs;
  FuseAdapter adapter;
};

constexpr Ino kVolumeDirIno = fixture::kDirUniqueId + 2;

std::optional<fixture::MountedVolume> prepared_volume(fixture::WritableVolume& volume) {
  return fixture::prepared(volume);
}

// TU-54-57
TEST(FuseAdapterTest, OpensAFileForWritingOnAReadWriteMount) {
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<fixture::MountedVolume> before = prepared_volume(volume);
  ASSERT_TRUE(before.has_value());
  WriteHarness harness(volume, std::move(*before));

  const fuse_file_info info = harness.opened_with(O_RDWR);

  EXPECT_TRUE(harness.sink.last_open.has_value());
  EXPECT_FALSE(harness.sink.last_err.has_value());
  harness.adapter.do_release(fake_req(), fixture::kFileIno, info);
}

// TU-54-58
TEST(FuseAdapterTest, RefusesToTruncateOnOpenOnAReadWriteMount) {
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<fixture::MountedVolume> before = prepared_volume(volume);
  ASSERT_TRUE(before.has_value());
  WriteHarness harness(volume, std::move(*before));

  [[maybe_unused]] const fuse_file_info info = harness.opened_with(O_WRONLY | O_TRUNC);

  EXPECT_EQ(harness.sink.last_err, to_errno(ErrorCode::kReadOnly));
  EXPECT_FALSE(harness.sink.last_open.has_value());
}

// TU-54-59
TEST(FuseAdapterTest, WritesIntoTheDirtyLayerAndRepliesWithTheWrittenBytes) {
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<fixture::MountedVolume> before = prepared_volume(volume);
  ASSERT_TRUE(before.has_value());
  WriteHarness harness(volume, std::move(*before));
  const std::vector<std::byte> data = fixture::pattern_of(100, 0x31);

  harness.adapter.do_write(fake_req(), fixture::kFileIno, data, 0);

  EXPECT_EQ(harness.sink.last_write, 100U);
  EXPECT_EQ(harness.flush.read(0, 100), data);
}

// TU-54-60
TEST(FuseAdapterTest, RefusesToWriteOnAReadOnlyMount) {
  Harness harness(two_children_tree());
  const std::vector<std::byte> data(4, std::byte{1});

  harness.adapter.do_write(fake_req(), 2, data, 0);

  EXPECT_EQ(harness.sink.last_err, to_errno(ErrorCode::kReadOnly));
  EXPECT_FALSE(harness.sink.last_write.has_value());
}

// TU-54-61
TEST(FuseAdapterTest, RepliesWithEinvalToAWriteAtANegativeOffset) {
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<fixture::MountedVolume> before = prepared_volume(volume);
  ASSERT_TRUE(before.has_value());
  WriteHarness harness(volume, std::move(*before));
  const std::vector<std::byte> data(4, std::byte{1});

  harness.adapter.do_write(fake_req(), fixture::kFileIno, data, -1);

  EXPECT_EQ(harness.sink.last_err, EINVAL);
}

// TU-54-62
TEST(FuseAdapterTest, RepliesWithTheErrnoOfAFailedWrite) {
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<fixture::MountedVolume> before = prepared_volume(volume);
  ASSERT_TRUE(before.has_value());
  WriteHarness harness(volume, std::move(*before));
  const std::vector<std::byte> data(4, std::byte{1});

  harness.adapter.do_write(fake_req(), kVolumeDirIno, data, 0);

  EXPECT_EQ(harness.sink.last_err, to_errno(ErrorCode::kIsDirectory));
}

// TU-54-63
TEST(FuseAdapterTest, RepliesWithEioToAWriteAfterAMediumChange) {
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<fixture::MountedVolume> before = prepared_volume(volume);
  ASSERT_TRUE(before.has_value());
  WriteHarness harness(volume, std::move(*before));
  volume.lock().medium().report_change();
  const std::vector<std::byte> data(4, std::byte{1});

  harness.adapter.do_write(fake_req(), fixture::kFileIno, data, 0);

  EXPECT_EQ(harness.sink.last_err, to_errno(ErrorCode::kMediaChanged));
  EXPECT_TRUE(harness.flush.dirty.dirty_files().empty());
}

// TU-54-64
TEST(FuseAdapterTest, RepliesToFsyncWithoutWritingTheDisc) {
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<fixture::MountedVolume> before = prepared_volume(volume);
  ASSERT_TRUE(before.has_value());
  WriteHarness harness(volume, std::move(*before));
  harness.flush.flusher.start();
  int records = 0;
  volume.device().attach_record_sink(std::make_unique<CountingRecordSink>(records));
  harness.adapter.do_write(fake_req(), fixture::kFileIno, fixture::pattern_of(100, 0x32), 0);

  harness.adapter.do_fsync(fake_req(), fixture::kFileIno);

  EXPECT_EQ(harness.sink.last_err, 0);
  EXPECT_EQ(records, 0);
  EXPECT_FALSE(harness.flush.dirty.dirty_files().empty());
}

// 失敗の後の書き直しが flush_interval まで起きない設定。
Flusher::Config retried_after_a_second(Flusher::Config config = Flusher::Config{}) {
  config.flush_interval = std::chrono::seconds{1};
  return config;
}

// flush_interval の後の書き出しで書いた範囲の WRITE(12) を失敗させ、エラー状態が立つまで待つ。
void fail_a_flush(fixture::WritableVolume& volume, WriteHarness& harness, std::size_t bytes = 100) {
  volume.device().add_injection_rule(fixture::fail_writes(1000));
  harness.flush.flusher.start();
  harness.adapter.do_write(fake_req(), fixture::kFileIno, fixture::pattern_of(bytes, 0x34), 0);
  const auto deadline = std::chrono::steady_clock::now() + fixture::kReplyTimeout;
  while (!harness.flush.flusher.has_failed() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds{10});
  }
  ASSERT_TRUE(harness.flush.flusher.has_failed());
}

// TU-54-67
TEST(FuseAdapterTest, RepliesWithEioToFlushAfterAFailedFlush) {
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<fixture::MountedVolume> before = prepared_volume(volume);
  ASSERT_TRUE(before.has_value());
  WriteHarness harness(volume, std::move(*before), retried_after_a_second());
  fail_a_flush(volume, harness);
  harness.sink.last_err.reset();

  harness.adapter.do_flush(fake_req());

  EXPECT_EQ(harness.sink.last_err, to_errno(ErrorCode::kDeviceIo));
}

// TU-54-68
TEST(FuseAdapterTest, RepliesWithEioToFsyncAfterAFailedFlush) {
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<fixture::MountedVolume> before = prepared_volume(volume);
  ASSERT_TRUE(before.has_value());
  WriteHarness harness(volume, std::move(*before), retried_after_a_second());
  fail_a_flush(volume, harness);
  harness.sink.last_err.reset();

  harness.adapter.do_fsync(fake_req(), fixture::kFileIno);

  EXPECT_EQ(harness.sink.last_err, to_errno(ErrorCode::kDeviceIo));
}

// TU-54-69
TEST(FuseAdapterTest, RepliesToFlushWithSuccessWithoutAFailedFlush) {
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<fixture::MountedVolume> before = prepared_volume(volume);
  ASSERT_TRUE(before.has_value());
  WriteHarness harness(volume, std::move(*before));

  harness.adapter.do_flush(fake_req());

  EXPECT_EQ(harness.sink.last_err, 0);
}

// TU-54-70
TEST(FuseAdapterTest, HoldsTheReplyToAWriteOverTheLimit) {
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<fixture::MountedVolume> before = prepared_volume(volume);
  ASSERT_TRUE(before.has_value());
  Flusher::Config config;
  config.dirty_limit = kEccBlockSize;
  WriteHarness harness(volume, std::move(*before), config);
  harness.adapter.do_write(fake_req(), fixture::kFileIno,
                           fixture::pattern_of(std::size_t{60} * 1024, 0x34), 0);
  const int replies = harness.sink.calls_now();

  harness.adapter.do_write(fake_req(), fixture::kFileIno,
                           fixture::pattern_of(std::size_t{60} * 1024, 0x36), off_t{60} * 1024);

  EXPECT_EQ(harness.sink.calls_now(), replies);
  EXPECT_EQ(harness.flush.dirty.total_bytes(), 120U * 1024);
}

// TU-54-71
TEST(FuseAdapterTest, WritesAtHalfOfTheDirtyLimitWithoutFsync) {
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<fixture::MountedVolume> before = prepared_volume(volume);
  ASSERT_TRUE(before.has_value());
  Flusher::Config config;
  config.dirty_limit = std::uint64_t{2} * kEccBlockSize;
  WriteHarness harness(volume, std::move(*before), config);
  harness.flush.flusher.start();

  harness.adapter.do_write(fake_req(), fixture::kFileIno, fixture::pattern_of(kEccBlockSize, 0x37),
                           0);

  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{10};
  while (harness.flush.dirty.total_bytes() != 0 && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds{10});
  }
  EXPECT_EQ(harness.flush.dirty.total_bytes(), 0U);
}

// TU-54-72
TEST(FuseAdapterTest, ReadsWhileAThrottledWriteWaitsForItsReply) {
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<fixture::MountedVolume> before = prepared_volume(volume);
  ASSERT_TRUE(before.has_value());
  Flusher::Config config;
  config.dirty_limit = kEccBlockSize;
  WriteHarness harness(volume, std::move(*before), config);
  ASSERT_TRUE(harness.flush.wrote(0, fixture::pattern_of(std::size_t{60} * 1024, 0x38)));
  const fuse_file_info info{};

  harness.adapter.do_write(fake_req(), fixture::kFileIno,
                           fixture::pattern_of(std::size_t{60} * 1024, 0x39), off_t{60} * 1024);
  const int after_write = harness.sink.calls_now();
  harness.adapter.do_read(fake_req(), fixture::kFileIno, 100, 0, info);
  const int after_read = harness.sink.calls_now();
  harness.flush.flusher.start();

  EXPECT_EQ(after_write, 0);
  EXPECT_EQ(after_read, 1);
  ASSERT_TRUE(harness.sink.wait_for_calls(2));
  EXPECT_EQ(harness.sink.last_write, std::size_t{60} * 1024);
}

// TU-54-74
TEST(FuseAdapterTest, RepliesTheChangedAttributesOfASetattr) {
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<fixture::MountedVolume> before = prepared_volume(volume);
  ASSERT_TRUE(before.has_value());
  WriteHarness harness(volume, std::move(*before));
  struct stat attr{};
  attr.st_size = 300;

  harness.adapter.do_setattr(fake_req(), fixture::kFileIno, attr, FUSE_SET_ATTR_SIZE);

  ASSERT_TRUE(harness.sink.last_attr.has_value());
  EXPECT_EQ(harness.sink.last_attr->st_size, 300);
  EXPECT_FALSE(harness.sink.last_err.has_value());
}

// TU-54-75
TEST(FuseAdapterTest, RefusesASetattrOnAReadOnlyMount) {
  Harness harness(two_children_tree());
  struct stat attr{};

  harness.adapter.do_setattr(fake_req(), 2, attr, FUSE_SET_ATTR_SIZE);

  EXPECT_EQ(harness.sink.last_err, to_errno(ErrorCode::kReadOnly));
}

// TU-54-76
TEST(FuseAdapterTest, RepliesAnErrorOfASetattr) {
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<fixture::MountedVolume> before = prepared_volume(volume);
  ASSERT_TRUE(before.has_value());
  WriteHarness harness(volume, std::move(*before));
  struct stat attr{};

  harness.adapter.do_setattr(fake_req(), kVolumeDirIno, attr, FUSE_SET_ATTR_SIZE);

  EXPECT_EQ(harness.sink.last_err, EISDIR);
}

// TU-54-77
TEST(FuseAdapterTest, RefusesANegativeSizeOfASetattr) {
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<fixture::MountedVolume> before = prepared_volume(volume);
  ASSERT_TRUE(before.has_value());
  WriteHarness harness(volume, std::move(*before));
  struct stat attr{};
  attr.st_size = -1;

  harness.adapter.do_setattr(fake_req(), fixture::kFileIno, attr, FUSE_SET_ATTR_SIZE);

  EXPECT_EQ(harness.sink.last_err, EINVAL);
}

// TU-54-78
TEST(FuseAdapterTest, RepliesZeroToAFallocate) {
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<fixture::MountedVolume> before = prepared_volume(volume);
  ASSERT_TRUE(before.has_value());
  WriteHarness harness(volume, std::move(*before));

  harness.adapter.do_fallocate(fake_req(), fixture::kFileIno, 0, 0, 4096);

  const Result<InodeAttr> attr =
      harness.flush.fs.getattr(harness.flush.source.acquire(), fixture::kFileIno);
  EXPECT_EQ(harness.sink.last_err, 0);
  ASSERT_NE(attr.value_or_null(), nullptr);
  EXPECT_EQ(attr.value_or_null()->size, 4096U);
}

// TU-54-79
TEST(FuseAdapterTest, RefusesAFallocateOnAReadOnlyMount) {
  Harness harness(two_children_tree());

  harness.adapter.do_fallocate(fake_req(), 2, 0, 0, 4096);

  EXPECT_EQ(harness.sink.last_err, to_errno(ErrorCode::kReadOnly));
}

// TU-54-80
TEST(FuseAdapterTest, RefusesAFallocateWithANegativeOffsetOrAnEmptyLength) {
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<fixture::MountedVolume> before = prepared_volume(volume);
  ASSERT_TRUE(before.has_value());
  WriteHarness harness(volume, std::move(*before));

  harness.adapter.do_fallocate(fake_req(), fixture::kFileIno, 0, -1, 4096);
  const std::optional<int> negative = harness.sink.last_err;
  harness.adapter.do_fallocate(fake_req(), fixture::kFileIno, 0, 0, 0);

  EXPECT_EQ(negative, EINVAL);
  EXPECT_EQ(harness.sink.last_err, EINVAL);
}

// TU-54-81
TEST(FuseAdapterTest, RepliesEopnotsuppToAnUnsupportedFallocateMode) {
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<fixture::MountedVolume> before = prepared_volume(volume);
  ASSERT_TRUE(before.has_value());
  WriteHarness harness(volume, std::move(*before));

  harness.adapter.do_fallocate(fake_req(), fixture::kFileIno, FALLOC_FL_UNSHARE_RANGE, 0, 4096);

  EXPECT_EQ(harness.sink.last_err, EOPNOTSUPP);
}

// TU-54-82
TEST(FuseAdapterTest, MapsTheFallocateModesOfTheKernel) {
  EXPECT_EQ(fallocate_mode_of(0), FallocateMode::kReserve);
  EXPECT_EQ(fallocate_mode_of(FALLOC_FL_KEEP_SIZE), FallocateMode::kReserveKeepSize);
  EXPECT_EQ(fallocate_mode_of(FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE),
            FallocateMode::kPunchHole);
  EXPECT_EQ(fallocate_mode_of(FALLOC_FL_ZERO_RANGE), FallocateMode::kZeroRange);
  EXPECT_EQ(fallocate_mode_of(FALLOC_FL_ZERO_RANGE | FALLOC_FL_KEEP_SIZE),
            FallocateMode::kZeroRangeKeepSize);
}

// TU-54-83
TEST(FuseAdapterTest, MapsAnUnknownFallocateModeToUnsupported) {
  EXPECT_EQ(fallocate_mode_of(FALLOC_FL_UNSHARE_RANGE), FallocateMode::kUnsupported);
  EXPECT_EQ(fallocate_mode_of(FALLOC_FL_PUNCH_HOLE), FallocateMode::kUnsupported);
}

// TU-54-90
TEST(FuseAdapterTest, MapsTheCollapseAndInsertModesToUnsupported) {
  EXPECT_EQ(fallocate_mode_of(FALLOC_FL_COLLAPSE_RANGE), FallocateMode::kUnsupported);
  EXPECT_EQ(fallocate_mode_of(FALLOC_FL_INSERT_RANGE), FallocateMode::kUnsupported);
}

// 書き出した範囲を編集で捨てさせて、書き直しが Turn を待つ所まで進める。応答は捨てた編集の 1 回。
void drop_the_first_round(WriteHarness& harness, fixture::StageHold& hold) {
  ASSERT_TRUE(harness.flush.wrote(0, fixture::pattern_of(kEccBlockSize, 0x41)));
  harness.flush.flusher.start();
  harness.flush.wake();
  hold.until_data_stage();
  struct stat attr{};
  attr.st_size = 100;
  harness.adapter.do_setattr(fake_req(), fixture::kFileIno, attr, FUSE_SET_ATTR_SIZE);
  hold.until_record_stage();
  ASSERT_EQ(harness.sink.calls_now(), 1);
}

// TU-54-91
TEST(FuseAdapterTest, HoldsTheReplyToAResizeOfAFileBeingRewritten) {
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<fixture::MountedVolume> before = prepared_volume(volume);
  ASSERT_TRUE(before.has_value());
  WriteHarness harness(volume, std::move(*before), fixture::eager());
  struct stat attr{};
  attr.st_size = 50;
  int calls_while_held = 0;

  {
    fixture::StageHold hold(harness.flush);
    drop_the_first_round(harness, hold);
    harness.adapter.do_setattr(fake_req(), fixture::kFileIno, attr, FUSE_SET_ATTR_SIZE);
    calls_while_held = harness.sink.calls_now();
  }

  EXPECT_EQ(calls_while_held, 1);
  ASSERT_TRUE(harness.sink.wait_for_calls(2));
  EXPECT_EQ(harness.sink.last_attr->st_size, 50);
  EXPECT_EQ(harness.sink.last_attr_timeout, harness.opts.attr_timeout_sec);
}

// TU-54-92
TEST(FuseAdapterTest, HoldsTheReplyToAFallocateOfAFileBeingRewritten) {
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<fixture::MountedVolume> before = prepared_volume(volume);
  ASSERT_TRUE(before.has_value());
  WriteHarness harness(volume, std::move(*before), fixture::eager());
  int calls_while_held = 0;

  {
    fixture::StageHold hold(harness.flush);
    drop_the_first_round(harness, hold);
    harness.adapter.do_fallocate(fake_req(), fixture::kFileIno, 0, 0, 4096);
    calls_while_held = harness.sink.calls_now();
  }

  EXPECT_EQ(calls_while_held, 1);
  ASSERT_TRUE(harness.sink.wait_for_calls(2));
  EXPECT_EQ(harness.sink.last_err, 0);
}

// TU-54-93
TEST(FuseAdapterTest, RepliesAtOnceToAModeChangeOfAFileBeingRewritten) {
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<fixture::MountedVolume> before = prepared_volume(volume);
  ASSERT_TRUE(before.has_value());
  WriteHarness harness(volume, std::move(*before), fixture::eager());
  struct stat attr{};
  attr.st_mode = 0640;
  int calls_while_held = 0;

  {
    fixture::StageHold hold(harness.flush);
    drop_the_first_round(harness, hold);
    harness.adapter.do_setattr(fake_req(), fixture::kFileIno, attr, FUSE_SET_ATTR_MODE);
    calls_while_held = harness.sink.calls_now();
  }

  EXPECT_EQ(calls_while_held, 2);
  EXPECT_TRUE(harness.flush.flushed());
}

// TU-54-84
TEST(FuseAdapterTest, TakesTheAttributesNamedByTheSetattrMask) {
  struct stat attr{};
  attr.st_size = 10;
  attr.st_mode = 0100600;
  attr.st_uid = 7;
  attr.st_gid = 8;
  attr.st_atim = timespec{.tv_sec = 100, .tv_nsec = 5000};
  attr.st_mtim = timespec{.tv_sec = 200, .tv_nsec = 0};
  const FileTime now = FileTime{std::chrono::seconds{999}};

  const AttrChange all =
      attr_change_of(attr,
                     FUSE_SET_ATTR_SIZE | FUSE_SET_ATTR_MODE | FUSE_SET_ATTR_UID |
                         FUSE_SET_ATTR_GID | FUSE_SET_ATTR_ATIME | FUSE_SET_ATTR_MTIME,
                     now);
  const AttrChange none = attr_change_of(attr, 0, now);

  EXPECT_EQ(all.size, 10U);
  EXPECT_EQ(all.mode, 0100600U);
  EXPECT_EQ(all.uid, 7U);
  EXPECT_EQ(all.gid, 8U);
  EXPECT_EQ(all.access, FileTime{std::chrono::microseconds{100'000'005}});
  EXPECT_EQ(all.modify, FileTime{std::chrono::seconds{200}});
  EXPECT_FALSE(none.size.has_value() || none.mode.has_value() || none.uid.has_value() ||
               none.gid.has_value() || none.access.has_value() || none.modify.has_value());
}

// TU-54-85
TEST(FuseAdapterTest, TakesTheCurrentTimeForTheNowFlags) {
  const struct stat attr{};
  const FileTime now = FileTime{std::chrono::seconds{999}};

  const AttrChange change =
      attr_change_of(attr, FUSE_SET_ATTR_ATIME_NOW | FUSE_SET_ATTR_MTIME_NOW, now);

  EXPECT_EQ(change.access, now);
  EXPECT_EQ(change.modify, now);
}

// TU-54-86
TEST(FuseAdapterTest, RepliesWithEioToASetattrAfterAMediumChange) {
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<fixture::MountedVolume> before = prepared_volume(volume);
  ASSERT_TRUE(before.has_value());
  WriteHarness harness(volume, std::move(*before));
  volume.lock().medium().report_change();
  struct stat attr{};

  harness.adapter.do_setattr(fake_req(), fixture::kFileIno, attr, FUSE_SET_ATTR_SIZE);

  EXPECT_EQ(harness.sink.last_err, to_errno(ErrorCode::kMediaChanged));
}

// TU-54-87
TEST(FuseAdapterTest, RepliesWithEioToAFallocateAfterAMediumChange) {
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<fixture::MountedVolume> before = prepared_volume(volume);
  ASSERT_TRUE(before.has_value());
  WriteHarness harness(volume, std::move(*before));
  volume.lock().medium().report_change();

  harness.adapter.do_fallocate(fake_req(), fixture::kFileIno, 0, 0, 4096);

  EXPECT_EQ(harness.sink.last_err, to_errno(ErrorCode::kMediaChanged));
}

// TU-54-88
TEST(FuseAdapterTest, LetsTheFlusherRecordASetattrAfterTheFlushInterval) {
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<fixture::MountedVolume> before = prepared_volume(volume);
  ASSERT_TRUE(before.has_value());
  Flusher::Config config;
  config.flush_interval = std::chrono::seconds{1};
  WriteHarness harness(volume, std::move(*before), config);
  harness.flush.flusher.start();
  struct stat attr{};
  attr.st_uid = 321;

  harness.adapter.do_setattr(fake_req(), fixture::kFileIno, attr, FUSE_SET_ATTR_UID);

  bool is_recorded = false;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{10};
  while (!is_recorded && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds{50});
    const EditGuard edits = harness.flush.writer.hold_edits();
    is_recorded = harness.flush.writer.unrecorded_inos(edits).empty();
  }
  EXPECT_TRUE(is_recorded);
}

// 書き込みできるボリュームのマウントの組み立て。
std::unique_ptr<WriteHarness> writable(fixture::WritableVolume& volume) {
  std::optional<fixture::MountedVolume> before = prepared_volume(volume);
  if (!before.has_value()) {
    return nullptr;
  }
  return std::make_unique<WriteHarness>(volume, std::move(*before));
}

constexpr Caller kCreator{.uid = 1000, .gid = 100, .has_cap_sys_admin = false};

void expect_erofs(FakeReplySink& sink) {
  EXPECT_EQ(sink.last_err, EROFS);
  sink.last_err.reset();
}

// TU-54-94
TEST(FuseAdapterTest, RefusesNamespaceOperationsOnAReadOnlyMount) {
  Harness harness(two_children_tree());
  fuse_file_info info{};

  harness.adapter.do_create(fake_req(), 1, "a", 0644, info, kCreator);
  expect_erofs(harness.sink);
  harness.adapter.do_mknod(fake_req(), 1, "f", S_IFREG | 0644, kCreator);
  expect_erofs(harness.sink);
  harness.adapter.do_mkdir(fake_req(), 1, "b", 0755, kCreator);
  expect_erofs(harness.sink);
  harness.adapter.do_symlink(fake_req(), "t", 1, "c", kCreator);
  expect_erofs(harness.sink);
  harness.adapter.do_link(fake_req(), 2, 1, "d");
  expect_erofs(harness.sink);
  harness.adapter.do_unlink(fake_req(), 1, "file.txt");
  expect_erofs(harness.sink);
  harness.adapter.do_rmdir(fake_req(), 1, "file.txt");
  expect_erofs(harness.sink);
  harness.adapter.do_rename(fake_req(), 1, "file.txt", 1, "e", 0);
  expect_erofs(harness.sink);

  EXPECT_EQ(harness.sink.calls, 8);
}

// TU-54-95
TEST(FuseAdapterTest, RepliesToCreateWithTheNewFileAndAHandle) {
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  const std::unique_ptr<WriteHarness> harness = writable(volume);
  ASSERT_NE(harness, nullptr);
  fuse_file_info info{};

  harness->adapter.do_create(fake_req(), kRootIno, "new", 0644, info, kCreator);

  ASSERT_TRUE(harness->sink.last_entry.has_value());
  EXPECT_EQ(harness->sink.last_entry->ino, fixture::kNextUniqueId + 2);
  EXPECT_NE(info.fh, 0U);
  harness->adapter.do_release(fake_req(), fixture::kNextUniqueId + 2, info);
}

// TU-54-96
TEST(FuseAdapterTest, RepliesWithAnEntryToMkdirSymlinkAndLink) {
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  const std::unique_ptr<WriteHarness> harness = writable(volume);
  ASSERT_NE(harness, nullptr);

  harness->adapter.do_mkdir(fake_req(), kRootIno, "sub", 0755, kCreator);
  const std::optional<fuse_entry_param> made = harness->sink.last_entry;
  harness->adapter.do_symlink(fake_req(), "target", kRootIno, "link", kCreator);
  const std::optional<fuse_entry_param> linked = harness->sink.last_entry;
  harness->adapter.do_link(fake_req(), fixture::kFileIno, kRootIno, "alias");

  ASSERT_TRUE(made.has_value());
  EXPECT_TRUE(S_ISDIR(made->attr.st_mode));
  ASSERT_TRUE(linked.has_value());
  EXPECT_TRUE(S_ISLNK(linked->attr.st_mode));
  ASSERT_TRUE(harness->sink.last_entry.has_value());
  EXPECT_EQ(harness->sink.last_entry->ino, fixture::kFileIno);
}

// TU-54-97
TEST(FuseAdapterTest, RepliesWithZeroToUnlinkRmdirAndRename) {
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  const std::unique_ptr<WriteHarness> harness = writable(volume);
  ASSERT_NE(harness, nullptr);
  harness->adapter.do_mkdir(fake_req(), kRootIno, "e", 0755, kCreator);

  harness->adapter.do_rename(fake_req(), kRootIno, "file", kRootIno, "renamed", 0);
  const std::optional<int> renamed = harness->sink.last_err;
  harness->adapter.do_rmdir(fake_req(), kRootIno, "e");
  const std::optional<int> removed = harness->sink.last_err;
  harness->adapter.do_unlink(fake_req(), kRootIno, "renamed");

  EXPECT_EQ(renamed, 0);
  EXPECT_EQ(removed, 0);
  EXPECT_EQ(harness->sink.last_err, 0);
}

// TU-54-98
TEST(FuseAdapterTest, RepliesWithEexistToCreatingAnExistingName) {
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  const std::unique_ptr<WriteHarness> harness = writable(volume);
  ASSERT_NE(harness, nullptr);
  fuse_file_info info{};

  harness->adapter.do_create(fake_req(), kRootIno, "file", 0644, info, kCreator);

  EXPECT_EQ(harness->sink.last_err, EEXIST);
}

// TU-54-99
TEST(FuseAdapterTest, RefusesAnExchangingRename) {
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  const std::unique_ptr<WriteHarness> harness = writable(volume);
  ASSERT_NE(harness, nullptr);

  harness->adapter.do_rename(fake_req(), kRootIno, "file", kRootIno, "dir", RENAME_EXCHANGE);

  EXPECT_EQ(harness->sink.last_err, EINVAL);
}

// TU-54-100
TEST(FuseAdapterTest, RefusesANoReplaceRenameOntoAnExistingName) {
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  const std::unique_ptr<WriteHarness> harness = writable(volume);
  ASSERT_NE(harness, nullptr);
  harness->adapter.do_symlink(fake_req(), "t", kRootIno, "other", kCreator);

  harness->adapter.do_rename(fake_req(), kRootIno, "file", kRootIno, "other", RENAME_NOREPLACE);

  EXPECT_EQ(harness->sink.last_err, EEXIST);
}

// TU-54-101
TEST(FuseAdapterTest, ReadsAndWritesAnUnlinkedOpenFile) {
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  const std::unique_ptr<WriteHarness> harness = writable(volume);
  ASSERT_NE(harness, nullptr);
  const fuse_file_info info = harness->opened_with(O_RDWR);
  harness->adapter.do_unlink(fake_req(), kRootIno, "file");
  const std::vector<std::byte> data(4, std::byte{'z'});

  harness->adapter.do_write(fake_req(), fixture::kFileIno, data, 0);
  harness->adapter.do_read(fake_req(), fixture::kFileIno, 4, 0, info);

  ASSERT_TRUE(harness->sink.last_buf.has_value());
  EXPECT_EQ(*harness->sink.last_buf, std::vector<char>(4, 'z'));
  harness->adapter.do_release(fake_req(), fixture::kFileIno, info);
}

// TU-54-102
TEST(FuseAdapterTest, RemovesAnUnlinkedFileOnRelease) {
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  const std::unique_ptr<WriteHarness> harness = writable(volume);
  ASSERT_NE(harness, nullptr);
  const fuse_file_info info = harness->opened_with(O_RDWR);
  harness->adapter.do_unlink(fake_req(), kRootIno, "file");

  harness->adapter.do_release(fake_req(), fixture::kFileIno, info);

  EXPECT_EQ(harness->flush.source.acquire().node(fixture::kFileIno), nullptr);
}

// TU-54-103
TEST(FuseAdapterTest, ForgetsTheOpenCountWhenTheOpenReplyFails) {
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  const std::unique_ptr<WriteHarness> harness = writable(volume);
  ASSERT_NE(harness, nullptr);
  harness->sink.fail_open = true;
  static_cast<void>(harness->opened_with(O_RDWR));

  harness->adapter.do_unlink(fake_req(), kRootIno, "file");

  EXPECT_EQ(harness->flush.source.acquire().node(fixture::kFileIno), nullptr);
}

// 書き出しのスレッドが、記録していない編集をすべて記録したか。
bool is_recorded_in_time(WriteHarness& harness) {
  bool is_recorded = false;
  const auto deadline = std::chrono::steady_clock::now() + fixture::kReplyTimeout;
  while (!is_recorded && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds{50});
    const EditGuard edits = harness.flush.writer.hold_edits();
    is_recorded = harness.flush.writer.unrecorded_inos(edits).empty();
  }
  return is_recorded;
}

// TU-54-104
TEST(FuseAdapterTest, TellsTheFlusherAboutTheParentOfANewDirectory) {
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<fixture::MountedVolume> before = prepared_volume(volume);
  ASSERT_TRUE(before.has_value());
  Flusher::Config config;
  config.flush_interval = std::chrono::seconds{1};
  WriteHarness harness(volume, std::move(*before), config);
  harness.flush.flusher.start();

  harness.adapter.do_mkdir(fake_req(), kRootIno, "sub", 0755, kCreator);

  EXPECT_TRUE(is_recorded_in_time(harness));
}

// TU-54-105
TEST(FuseAdapterTest, RepliesWithEioToCreatingAfterAMediumChange) {
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  const std::unique_ptr<WriteHarness> harness = writable(volume);
  ASSERT_NE(harness, nullptr);
  volume.lock().medium().report_change();
  fuse_file_info info{};

  harness->adapter.do_create(fake_req(), kRootIno, "new", 0644, info, kCreator);

  EXPECT_EQ(harness->sink.last_err, to_errno(ErrorCode::kMediaChanged));
}

// TU-54-106
TEST(FuseAdapterTest, RepliesWithEnoentToOpeningAMissingNodeOnAReadWriteMount) {
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  const std::unique_ptr<WriteHarness> harness = writable(volume);
  ASSERT_NE(harness, nullptr);
  fuse_file_info info{};

  harness->adapter.do_open(fake_req(), 9999, info);

  EXPECT_EQ(harness->sink.last_err, ENOENT);
}

// TU-54-107
TEST(FuseAdapterTest, RepliesWithEexistToMakingAnExistingDirectory) {
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  const std::unique_ptr<WriteHarness> harness = writable(volume);
  ASSERT_NE(harness, nullptr);

  harness->adapter.do_mkdir(fake_req(), kRootIno, "dir", 0755, kCreator);

  EXPECT_EQ(harness->sink.last_err, EEXIST);
}

// TU-54-108
TEST(FuseAdapterTest, ForgetsTheOpenCountWhenTheCreateReplyFails) {
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  const std::unique_ptr<WriteHarness> harness = writable(volume);
  ASSERT_NE(harness, nullptr);
  harness->sink.fail_open = true;
  fuse_file_info info{};
  harness->adapter.do_create(fake_req(), kRootIno, "new", 0644, info, kCreator);

  harness->adapter.do_unlink(fake_req(), kRootIno, "new");

  EXPECT_EQ(harness->flush.source.acquire().node(fixture::kNextUniqueId + 2), nullptr);
}

std::optional<XattrEntry> stored_xattr(WriteHarness& harness, std::string_view name) {
  Logger quiet;
  const Snapshot snapshot = harness.flush.source.acquire();
  for (const XattrEntry& entry :
       collect_xattrs(snapshot.node(fixture::kFileIno)->xattr_spaces(), quiet)) {
    if (entry.name == name) {
      return entry;
    }
  }
  return std::nullopt;
}

// TU-54-110
TEST(FuseAdapterTest, SetsAnXattrOnAReadWriteMount) {
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<fixture::MountedVolume> before = prepared_volume(volume);
  ASSERT_TRUE(before.has_value());
  WriteHarness harness(volume, std::move(*before));
  const std::vector<std::byte> value(3, std::byte{'v'});

  harness.adapter.do_setxattr(fake_req(), fixture::kFileIno, "user.a", value, 0);

  EXPECT_EQ(harness.sink.last_err, 0);
  EXPECT_TRUE(stored_xattr(harness, "user.a").has_value());
}

// TU-54-111
TEST(FuseAdapterTest, RepliesEexistToXattrCreateOfAnExistingName) {
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<fixture::MountedVolume> before = prepared_volume(volume);
  ASSERT_TRUE(before.has_value());
  WriteHarness harness(volume, std::move(*before));
  const std::vector<std::byte> value(3, std::byte{'v'});
  harness.adapter.do_setxattr(fake_req(), fixture::kFileIno, "user.a", value, 0);

  harness.adapter.do_setxattr(fake_req(), fixture::kFileIno, "user.a", value, XATTR_CREATE);

  EXPECT_EQ(harness.sink.last_err, EEXIST);
}

// TU-54-112
TEST(FuseAdapterTest, RepliesEnodataToXattrReplaceOfAMissingName) {
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<fixture::MountedVolume> before = prepared_volume(volume);
  ASSERT_TRUE(before.has_value());
  WriteHarness harness(volume, std::move(*before));
  const std::vector<std::byte> value(3, std::byte{'v'});

  harness.adapter.do_setxattr(fake_req(), fixture::kFileIno, "user.a", value, XATTR_REPLACE);

  EXPECT_EQ(harness.sink.last_err, ENODATA);
}

// TU-54-113
TEST(FuseAdapterTest, RemovesAnXattrOnAReadWriteMount) {
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<fixture::MountedVolume> before = prepared_volume(volume);
  ASSERT_TRUE(before.has_value());
  WriteHarness harness(volume, std::move(*before));
  const std::vector<std::byte> value(3, std::byte{'v'});
  harness.adapter.do_setxattr(fake_req(), fixture::kFileIno, "user.a", value, 0);

  harness.adapter.do_removexattr(fake_req(), fixture::kFileIno, "user.a");

  EXPECT_EQ(harness.sink.last_err, 0);
  EXPECT_FALSE(stored_xattr(harness, "user.a").has_value());
}

// TU-54-114
TEST(FuseAdapterTest, RefusesSetxattrOnAReadOnlyMount) {
  Harness harness(two_children_tree());
  const std::vector<std::byte> value(3, std::byte{'v'});

  harness.adapter.do_setxattr(fake_req(), 2, "user.a", value, 0);

  EXPECT_EQ(harness.sink.last_err, to_errno(ErrorCode::kReadOnly));
}

// TU-54-115
TEST(FuseAdapterTest, RefusesRemovexattrOnAReadOnlyMount) {
  Harness harness(two_children_tree());

  harness.adapter.do_removexattr(fake_req(), 2, "user.a");

  EXPECT_EQ(harness.sink.last_err, to_errno(ErrorCode::kReadOnly));
}

// TU-54-116
TEST(FuseAdapterTest, RepliesWithEioToSetxattrAfterAMediumChange) {
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<fixture::MountedVolume> before = prepared_volume(volume);
  ASSERT_TRUE(before.has_value());
  WriteHarness harness(volume, std::move(*before));
  volume.lock().medium().report_change();
  const std::vector<std::byte> value(3, std::byte{'v'});

  harness.adapter.do_setxattr(fake_req(), fixture::kFileIno, "user.a", value, 0);

  EXPECT_EQ(harness.sink.last_err, to_errno(ErrorCode::kMediaChanged));
}

// TU-54-117
TEST(FuseAdapterTest, RepliesWithEioToRemovexattrAfterAMediumChange) {
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<fixture::MountedVolume> before = prepared_volume(volume);
  ASSERT_TRUE(before.has_value());
  WriteHarness harness(volume, std::move(*before));
  volume.lock().medium().report_change();

  harness.adapter.do_removexattr(fake_req(), fixture::kFileIno, "user.a");

  EXPECT_EQ(harness.sink.last_err, to_errno(ErrorCode::kMediaChanged));
}

// 一時ディレクトリに置いた、識別鍵を待つジャーナル。書き出しの部品より先に作り、後に壊す
struct WaitingJournal {
  WaitingJournal() : root(make_root()), store(calls, logger, root, std::uint64_t{1} << 40U) {
    static_cast<void>(store.prepare_root());
  }
  WaitingJournal(const WaitingJournal&) = delete;
  WaitingJournal& operator=(const WaitingJournal&) = delete;
  WaitingJournal(WaitingJournal&&) = delete;
  WaitingJournal& operator=(WaitingJournal&&) = delete;
  ~WaitingJournal() {
    store.close();
    std::filesystem::remove_all(std::filesystem::path(root).parent_path());
  }

  static std::string make_root() {
    std::string pattern =
        (std::filesystem::temp_directory_path() / "rurifs-adapter-journal-XXXXXX").string();
    if (::mkdtemp(pattern.data()) == nullptr) {
      return {};
    }
    return pattern + "/rurifs";
  }

  // 書き出しの部品に識別鍵を記録させ、FUSE の要求から呼ばせる
  void attach(WriteHarness& harness) {
    journal.set_key_recorder(&harness.flush.flusher);
    harness.adapter.set_journal(&journal);
  }

  fixture::FaultyFileCalls calls;
  Logger logger;
  std::string root;
  JournalStore store;
  Journal journal{store, calls, logger, StateRecord{}, std::nullopt};
};

// TU-54-118
TEST(FuseAdapterTest, RecordsTheJournalKeyBeforeTheFirstWrite) {
  WaitingJournal waiting;
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<fixture::MountedVolume> before = prepared_volume(volume);
  ASSERT_TRUE(before.has_value());
  WriteHarness harness(volume, std::move(*before));
  waiting.attach(harness);

  harness.adapter.do_write(fake_req(), fixture::kFileIno, fixture::pattern_of(4, 0x35), 0);

  EXPECT_EQ(waiting.journal.state(), Journal::State::kActive);
}

// TU-54-119
TEST(FuseAdapterTest, RecordsTheJournalKeyBeforeANamespaceChange) {
  WaitingJournal waiting;
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<fixture::MountedVolume> before = prepared_volume(volume);
  ASSERT_TRUE(before.has_value());
  WriteHarness harness(volume, std::move(*before));
  waiting.attach(harness);

  harness.adapter.do_unlink(fake_req(), kRootIno, "file");

  EXPECT_EQ(waiting.journal.state(), Journal::State::kActive);
}

// TU-54-120
TEST(FuseAdapterTest, RecordsTheJournalKeyBeforeASetattr) {
  WaitingJournal waiting;
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<fixture::MountedVolume> before = prepared_volume(volume);
  ASSERT_TRUE(before.has_value());
  WriteHarness harness(volume, std::move(*before));
  waiting.attach(harness);
  struct stat attr{};
  attr.st_mode = 0600;

  harness.adapter.do_setattr(fake_req(), fixture::kFileIno, attr, FUSE_SET_ATTR_MODE);

  EXPECT_EQ(waiting.journal.state(), Journal::State::kActive);
}

// TU-54-121
TEST(FuseAdapterTest, RecordsTheJournalKeyBeforeAFallocate) {
  WaitingJournal waiting;
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<fixture::MountedVolume> before = prepared_volume(volume);
  ASSERT_TRUE(before.has_value());
  WriteHarness harness(volume, std::move(*before));
  waiting.attach(harness);

  harness.adapter.do_fallocate(fake_req(), fixture::kFileIno, 0, 0, 4096);

  EXPECT_EQ(waiting.journal.state(), Journal::State::kActive);
}

// TU-54-122
TEST(FuseAdapterTest, RecordsTheJournalKeyBeforeASetxattr) {
  WaitingJournal waiting;
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<fixture::MountedVolume> before = prepared_volume(volume);
  ASSERT_TRUE(before.has_value());
  WriteHarness harness(volume, std::move(*before));
  waiting.attach(harness);
  const std::vector<std::byte> value(3, std::byte{1});

  harness.adapter.do_setxattr(fake_req(), fixture::kFileIno, "user.a", value, 0);

  EXPECT_EQ(waiting.journal.state(), Journal::State::kActive);
}

// TU-54-123
TEST(FuseAdapterTest, RecordsTheJournalKeyBeforeARemovexattr) {
  WaitingJournal waiting;
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<fixture::MountedVolume> before = prepared_volume(volume);
  ASSERT_TRUE(before.has_value());
  WriteHarness harness(volume, std::move(*before));
  waiting.attach(harness);

  harness.adapter.do_removexattr(fake_req(), fixture::kFileIno, "user.a");

  EXPECT_EQ(waiting.journal.state(), Journal::State::kActive);
}

// TU-54-124
TEST(FuseAdapterTest, LeavesTheJournalKeyForAReadOperation) {
  WaitingJournal waiting;
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<fixture::MountedVolume> before = prepared_volume(volume);
  ASSERT_TRUE(before.has_value());
  WriteHarness harness(volume, std::move(*before));
  waiting.attach(harness);

  harness.adapter.do_getattr(fake_req(), fixture::kFileIno);

  EXPECT_EQ(waiting.journal.state(), Journal::State::kWaitingKey);
}

// TU-54-125
TEST(FuseAdapterTest, SynchronizesTheJournalOnFsync) {
  WaitingJournal waiting;
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<fixture::MountedVolume> before = prepared_volume(volume);
  ASSERT_TRUE(before.has_value());
  WriteHarness harness(volume, std::move(*before));
  waiting.attach(harness);
  harness.flush.dirty.set_journal(&waiting.journal);
  harness.adapter.do_write(fake_req(), fixture::kFileIno, fixture::pattern_of(4, 0x35), 0);
  const std::size_t before_sync = waiting.calls.count(fixture::FaultyFileCalls::Call::kSync);

  harness.adapter.do_fsync(fake_req(), fixture::kFileIno);

  EXPECT_EQ(harness.sink.last_err, 0);
  EXPECT_GT(waiting.calls.count(fixture::FaultyFileCalls::Call::kSync), before_sync);
}

// 記録したファイル "old" を消し、使える空きを 0 にして、書き出しのスレッドを動かした状態。
struct RemovedOnFullDisc {
  [[nodiscard]] bool prepare() {
    other = spaced.create("other");
    const Ino old = spaced.create("old");
    if (!spaced.wrote(other, 0, 100) || !spaced.wrote(old, 0, std::size_t{8} * kEccBlockSize) ||
        !spaced.flushed() || !spaced.reopened(0, 0)) {
      return false;
    }
    other = spaced.find("other");
    xattrs.emplace(spaced.harness->source, spaced.harness->writer, spaced.harness->space, logger);
    adapter.emplace(spaced.harness->fs, opts, logger, statistics, sink, &spaced.harness->flusher,
                    spaced.files.get(), spaced.names.get(), &*xattrs);
    spaced.harness->flusher.start();
    return spaced.removed("old") && spaced.usable() == 0;
  }

  // 消したファイルの場所が使える空きに戻るまで待つ。
  [[nodiscard]] bool has_recorded_the_removal() const {
    const auto deadline = std::chrono::steady_clock::now() + fixture::kReplyTimeout;
    while (spaced.usable() < 8) {
      if (std::chrono::steady_clock::now() >= deadline) {
        return false;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds{5});
    }
    return true;
  }

  // 書き出しのスレッドが応答に使うので、書き出しより後に壊す。
  FakeReplySink sink;
  MountOptions opts;
  Logger logger;
  Statistics statistics;
  fixture::Spaced spaced{10};
  std::optional<XattrEditor> xattrs;
  std::optional<FuseAdapter> adapter;
  Ino other = 0;
};

// TU-54-128
TEST(FuseAdapterTest, RefusesAWriteAndFreesTheRemovedSpace) {
  // Given
  RemovedOnFullDisc disc;
  ASSERT_TRUE(disc.prepare());

  // When
  disc.adapter->do_write(fake_req(), disc.other, fixture::pattern_of(100, 0x31), 0);

  // Then
  EXPECT_EQ(disc.sink.last_err, ENOSPC);
  EXPECT_TRUE(disc.has_recorded_the_removal());
}

// TU-54-129
TEST(FuseAdapterTest, RefusesAMkdirAndFreesTheRemovedSpace) {
  // Given
  RemovedOnFullDisc disc;
  ASSERT_TRUE(disc.prepare());

  // When
  disc.adapter->do_mkdir(fake_req(), kRootIno, "sub", 0755, kCreator);

  // Then
  EXPECT_EQ(disc.sink.last_err, ENOSPC);
  EXPECT_TRUE(disc.has_recorded_the_removal());
}

// TU-54-130
TEST(FuseAdapterTest, RefusesACreateAndFreesTheRemovedSpace) {
  // Given
  RemovedOnFullDisc disc;
  ASSERT_TRUE(disc.prepare());
  fuse_file_info info{};

  // When
  disc.adapter->do_create(fake_req(), kRootIno, "new", 0644, info, kCreator);

  // Then
  EXPECT_EQ(disc.sink.last_err, ENOSPC);
  EXPECT_TRUE(disc.has_recorded_the_removal());
}

// TU-54-131
TEST(FuseAdapterTest, RefusesToExtendAFileAndFreesTheRemovedSpace) {
  // Given
  RemovedOnFullDisc disc;
  ASSERT_TRUE(disc.prepare());
  struct stat attr{};
  attr.st_size = 100000;

  // When
  disc.adapter->do_setattr(fake_req(), disc.other, attr, FUSE_SET_ATTR_SIZE);

  // Then
  EXPECT_EQ(disc.sink.last_err, ENOSPC);
  EXPECT_TRUE(disc.has_recorded_the_removal());
}

// TU-54-132
TEST(FuseAdapterTest, RefusesAFallocateAndFreesTheRemovedSpace) {
  // Given
  RemovedOnFullDisc disc;
  ASSERT_TRUE(disc.prepare());

  // When
  disc.adapter->do_fallocate(fake_req(), disc.other, 0, 0, kEccBlockSize);

  // Then
  EXPECT_EQ(disc.sink.last_err, ENOSPC);
  EXPECT_TRUE(disc.has_recorded_the_removal());
}

// TU-54-133
TEST(FuseAdapterTest, RefusesASetxattrAndFreesTheRemovedSpace) {
  // Given
  RemovedOnFullDisc disc;
  ASSERT_TRUE(disc.prepare());
  const std::vector<std::byte> value = fixture::pattern_of(3000, 0x31);

  // When
  disc.adapter->do_setxattr(fake_req(), disc.other, "user.a", value, 0);

  // Then
  EXPECT_EQ(disc.sink.last_err, ENOSPC);
  EXPECT_TRUE(disc.has_recorded_the_removal());
}

// TU-54-134
TEST(FuseAdapterTest, RepliesToMknodWithTheNewRegularFile) {
  // Given
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  const std::unique_ptr<WriteHarness> harness = writable(volume);
  ASSERT_NE(harness, nullptr);

  // When
  harness->adapter.do_mknod(fake_req(), kRootIno, "new", S_IFREG | 0644, kCreator);

  // Then
  ASSERT_TRUE(harness->sink.last_entry.has_value());
  EXPECT_EQ(harness->sink.last_entry->ino, fixture::kNextUniqueId + 2);
  EXPECT_TRUE(S_ISREG(harness->sink.last_entry->attr.st_mode));
}

// TU-54-135
TEST(FuseAdapterTest, RefusesToMakeADeviceAFifoOrASocket) {
  // Given
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  const std::unique_ptr<WriteHarness> harness = writable(volume);
  ASSERT_NE(harness, nullptr);
  const std::uint64_t before = harness->flush.source.acquire().node_count();

  for (const mode_t type : {S_IFCHR, S_IFBLK, S_IFIFO, S_IFSOCK}) {
    // When
    harness->sink.last_err.reset();
    harness->adapter.do_mknod(fake_req(), kRootIno, "new", type | 0644, kCreator);

    // Then
    EXPECT_EQ(harness->sink.last_err, EROFS) << type;
  }
  EXPECT_EQ(harness->flush.source.acquire().node_count(), before);
}

// TU-54-136
TEST(FuseAdapterTest, RepliesWithEexistToMknodOfAnExistingName) {
  // Given
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  const std::unique_ptr<WriteHarness> harness = writable(volume);
  ASSERT_NE(harness, nullptr);

  // When
  harness->adapter.do_mknod(fake_req(), kRootIno, "file", S_IFREG | 0644, kCreator);

  // Then
  EXPECT_EQ(harness->sink.last_err, EEXIST);
}

// TU-54-137
TEST(FuseAdapterTest, RepliesWithEioToMknodAfterAMediumChange) {
  // Given
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  const std::unique_ptr<WriteHarness> harness = writable(volume);
  ASSERT_NE(harness, nullptr);
  volume.lock().medium().report_change();

  // When
  harness->adapter.do_mknod(fake_req(), kRootIno, "new", S_IFREG | 0644, kCreator);

  // Then
  EXPECT_EQ(harness->sink.last_err, to_errno(ErrorCode::kMediaChanged));
}

// TU-54-138
TEST(FuseAdapterTest, TellsTheFlusherAboutTheParentOfAMknod) {
  // Given
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<fixture::MountedVolume> before = prepared_volume(volume);
  ASSERT_TRUE(before.has_value());
  Flusher::Config config;
  config.flush_interval = std::chrono::seconds{1};
  WriteHarness harness(volume, std::move(*before), config);
  harness.flush.flusher.start();

  // When
  harness.adapter.do_mknod(fake_req(), kRootIno, "new", S_IFREG | 0644, kCreator);

  // Then
  EXPECT_TRUE(is_recorded_in_time(harness));
}

// TU-54-139
TEST(FuseAdapterTest, LookupRepliesWithTheFileItselfByDot) {
  // Given
  Harness harness(two_children_tree());

  // When
  harness.adapter.do_lookup(fake_req(), 2, ".");

  // Then
  ASSERT_TRUE(harness.sink.last_entry.has_value());
  EXPECT_EQ(harness.sink.last_entry->ino, 2U);
}

// TU-54-140
TEST(FuseAdapterTest, LookupRepliesWithTheParentDirectory) {
  // Given
  Harness harness(tree_with_a_subdirectory());

  // When
  harness.adapter.do_lookup(fake_req(), 2, "..");

  // Then
  ASSERT_TRUE(harness.sink.last_entry.has_value());
  EXPECT_EQ(harness.sink.last_entry->ino, 1U);
}

// 書き出しに 2 回続けて失敗し、変更する操作を断っている状態。
struct RefusingHarness {
  RefusingHarness() {
    std::optional<fixture::MountedVolume> before = prepared_volume(volume);
    if (!before.has_value()) {
      return;
    }
    Flusher::Config config;
    config.dirty_limit = kEccBlockSize;
    harness.emplace(volume, std::move(*before), config);
    volume.device().add_injection_rule(fixture::fail_writes(1000));
    harness->flush.flusher.start();
    harness->adapter.do_write(fake_req(), fixture::kFileIno,
                              fixture::pattern_of(std::size_t{60} * 1024, 0x37), 0);
    const auto deadline = std::chrono::steady_clock::now() + fixture::kReplyTimeout;
    while (!harness->flush.flusher.refuses_changes() &&
           std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds{5});
    }
    is_refusing = harness->flush.flusher.refuses_changes();
  }

  fixture::WritableVolume volume{fixture::kRoomyDiscBlocks};
  std::optional<WriteHarness> harness;
  bool is_refusing = false;
};

// TU-54-141
TEST(FuseAdapterTest, RefusesAWriteAfterGivingUp) {
  RefusingHarness refusing;
  ASSERT_TRUE(refusing.is_refusing);
  WriteHarness& harness = *refusing.harness;
  harness.sink.last_err.reset();
  const std::uint64_t dirty = harness.flush.dirty.total_bytes();

  harness.adapter.do_write(fake_req(), fixture::kFileIno, fixture::pattern_of(100, 0x38),
                           off_t{1} << 20);

  EXPECT_EQ(harness.sink.last_err, EIO);
  EXPECT_EQ(harness.flush.dirty.total_bytes(), dirty);
}

// TU-54-142
TEST(FuseAdapterTest, RefusesACreationAfterGivingUp) {
  RefusingHarness refusing;
  ASSERT_TRUE(refusing.is_refusing);
  WriteHarness& harness = *refusing.harness;
  harness.sink.last_err.reset();
  fuse_file_info info{};

  harness.adapter.do_create(fake_req(), kRootIno, "new", 0644, info, Caller{});

  EXPECT_EQ(harness.sink.last_err, EIO);
  EXPECT_EQ(harness.flush.source.acquire().root()->children().size(), 2U);
}

// TU-54-143
TEST(FuseAdapterTest, RefusesAnAttributeChangeAfterGivingUp) {
  RefusingHarness refusing;
  ASSERT_TRUE(refusing.is_refusing);
  WriteHarness& harness = *refusing.harness;
  harness.sink.last_err.reset();
  struct stat attr{};
  attr.st_mode = 0600;
  const std::uint32_t mode = harness.flush.source.acquire().node(fixture::kFileIno)->attr().mode;

  harness.adapter.do_setattr(fake_req(), fixture::kFileIno, attr, FUSE_SET_ATTR_MODE);

  EXPECT_EQ(harness.sink.last_err, EIO);
  EXPECT_EQ(harness.flush.source.acquire().node(fixture::kFileIno)->attr().mode, mode);
}

// TU-54-144
TEST(FuseAdapterTest, RefusesAnAllocationAfterGivingUp) {
  RefusingHarness refusing;
  ASSERT_TRUE(refusing.is_refusing);
  WriteHarness& harness = *refusing.harness;
  harness.sink.last_err.reset();

  harness.adapter.do_fallocate(fake_req(), fixture::kFileIno, 0, 0, 4096);

  EXPECT_EQ(harness.sink.last_err, EIO);
}

// TU-54-145
TEST(FuseAdapterTest, RefusesSettingAnXattrAfterGivingUp) {
  RefusingHarness refusing;
  ASSERT_TRUE(refusing.is_refusing);
  WriteHarness& harness = *refusing.harness;
  harness.sink.last_err.reset();

  harness.adapter.do_setxattr(fake_req(), fixture::kFileIno, "user.a", fixture::pattern_of(1, 0),
                              0);

  EXPECT_EQ(harness.sink.last_err, EIO);
}

// TU-54-146
TEST(FuseAdapterTest, RefusesRemovingAnXattrAfterGivingUp) {
  RefusingHarness refusing;
  ASSERT_TRUE(refusing.is_refusing);
  WriteHarness& harness = *refusing.harness;
  harness.sink.last_err.reset();

  harness.adapter.do_removexattr(fake_req(), fixture::kFileIno, "user.a");

  EXPECT_EQ(harness.sink.last_err, EIO);
}

// TU-54-147
TEST(FuseAdapterTest, StillReadsAfterGivingUp) {
  RefusingHarness refusing;
  ASSERT_TRUE(refusing.is_refusing);
  WriteHarness& harness = *refusing.harness;
  const fuse_file_info info = harness.opened_with(O_RDONLY);

  harness.adapter.do_read(fake_req(), fixture::kFileIno, 100, 0, info);

  ASSERT_TRUE(harness.sink.last_buf.has_value());
  const std::vector<std::byte> expected = fixture::pattern_of(100, 0x37);
  EXPECT_TRUE(std::ranges::equal(std::as_bytes(std::span{*harness.sink.last_buf}), expected));
  harness.adapter.do_release(fake_req(), fixture::kFileIno, info);
}

// TU-54-148
TEST(FuseAdapterTest, RepliesWithEioToAHeldWriteAfterTheSecondFailure) {
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<fixture::MountedVolume> before = prepared_volume(volume);
  ASSERT_TRUE(before.has_value());
  Flusher::Config config;
  config.dirty_limit = kEccBlockSize;
  WriteHarness harness(volume, std::move(*before), config);
  volume.device().add_injection_rule(fixture::fail_writes(1000));
  harness.adapter.do_write(fake_req(), fixture::kFileIno,
                           fixture::pattern_of(std::size_t{120} * 1024, 0x39), 0);
  ASSERT_EQ(harness.sink.calls_now(), 0);

  harness.flush.flusher.start();

  ASSERT_TRUE(harness.sink.wait_for_calls(1));
  EXPECT_EQ(harness.sink.last_err, EIO);
}

// TU-54-149
TEST(FuseAdapterTest, RepliesToFlushWithSuccessAfterARetrySucceeds) {
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<fixture::MountedVolume> before = prepared_volume(volume);
  ASSERT_TRUE(before.has_value());
  Flusher::Config config;
  config.dirty_limit = kEccBlockSize;
  WriteHarness harness(volume, std::move(*before), config);
  volume.device().add_injection_rule(fixture::fail_writes(3));
  harness.flush.flusher.start();
  harness.adapter.do_write(fake_req(), fixture::kFileIno,
                           fixture::pattern_of(std::size_t{60} * 1024, 0x3A), 0);
  ASSERT_TRUE(harness.flush.flushed());
  harness.sink.last_err.reset();

  harness.adapter.do_flush(fake_req());

  EXPECT_EQ(harness.sink.last_err, 0);
}

}  // namespace
}  // namespace rurifs
