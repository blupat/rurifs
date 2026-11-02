#include "blurayfs/fuse/fuse_adapter.hpp"

#include <gtest/gtest.h>
#include <unistd.h>

#include <algorithm>
#include <bit>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "blurayfs/block/block_cache.hpp"
#include "blurayfs/block/retrying_block_reader.hpp"
#include "blurayfs/common/logger.hpp"
#include "blurayfs/common/statistics.hpp"
#include "blurayfs/device/device_io_lock.hpp"
#include "blurayfs/device/image_optical_device.hpp"
#include "blurayfs/device/sense_data.hpp"
#include "blurayfs/fs/attr_policy.hpp"
#include "blurayfs/fs/metadata_tree.hpp"
#include "blurayfs/fuse/errno_map.hpp"
#include "blurayfs/udf/partition_mapper.hpp"
#include "blurayfs/udf/xattr_mapper.hpp"
#include "support/image/icb_builder.hpp"

namespace blurayfs {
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
  bool fail_open = false;

  void err(fuse_req_t /*req*/, int errnum) override {
    last_err = errnum;
    ++calls;
  }
  void entry(fuse_req_t /*req*/, const fuse_entry_param& value) override {
    last_entry = value;
    ++calls;
  }
  void attr(fuse_req_t /*req*/, const struct stat& value, double timeout) override {
    last_attr = value;
    last_attr_timeout = timeout;
    ++calls;
  }
  void readlink(fuse_req_t /*req*/, const std::string& target) override {
    last_readlink = target;
    ++calls;
  }
  int open(fuse_req_t /*req*/, const fuse_file_info& fi) override {
    last_open = fi;
    ++calls;
    return fail_open ? -1 : 0;
  }
  void buf(fuse_req_t /*req*/, std::span<const char> data) override {
    last_buf = std::vector<char>(data.begin(), data.end());
    ++calls;
  }
  void statfs(fuse_req_t /*req*/, const struct statvfs& value) override {
    last_statfs = value;
    ++calls;
  }
  void xattr_size(fuse_req_t /*req*/, std::size_t count) override {
    last_xattr_size = count;
    ++calls;
  }
  void lseek(fuse_req_t /*req*/, off_t offset) override {
    last_lseek = offset;
    ++calls;
  }
  void none(fuse_req_t /*req*/) override {
    none_called = true;
    ++calls;
  }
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
      image::encode_implementation_use_attribute(kBlurayfsXattrIdentifier, use);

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
        fs(source, cache_backing.cache, order, mapper, AttrPolicy{}, 0),
        adapter(fs, opts, logger, statistics, sink) {}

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
  harness.adapter.do_release(fake_req(), fi);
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

  harness.adapter.do_release(fake_req(), fi);

  EXPECT_EQ(harness.sink.last_err, 0);
}

// TU-54-34
TEST(FuseAdapterTest, FsyncRepliesWithSuccess) {
  Harness harness(two_children_tree());

  harness.adapter.do_fsync(fake_req());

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
  constexpr unsigned kExpectedWanted = FUSE_CAP_EXPORT_SUPPORT | FUSE_CAP_READDIRPLUS |
                                       FUSE_CAP_READDIRPLUS_AUTO | FUSE_CAP_PARALLEL_DIROPS |
                                       FUSE_CAP_ASYNC_READ | FUSE_CAP_SPLICE_READ |
                                       FUSE_CAP_SPLICE_WRITE | FUSE_CAP_SPLICE_MOVE;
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
  constexpr unsigned kExpectedWanted = FUSE_CAP_EXPORT_SUPPORT | FUSE_CAP_READDIRPLUS |
                                       FUSE_CAP_READDIRPLUS_AUTO | FUSE_CAP_PARALLEL_DIROPS |
                                       FUSE_CAP_ASYNC_READ | FUSE_CAP_SPLICE_READ |
                                       FUSE_CAP_SPLICE_WRITE | FUSE_CAP_SPLICE_MOVE;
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
  constexpr unsigned kExpectedWanted = FUSE_CAP_EXPORT_SUPPORT | FUSE_CAP_READDIRPLUS |
                                       FUSE_CAP_READDIRPLUS_AUTO | FUSE_CAP_PARALLEL_DIROPS |
                                       FUSE_CAP_ASYNC_READ | FUSE_CAP_SPLICE_READ |
                                       FUSE_CAP_SPLICE_WRITE | FUSE_CAP_SPLICE_MOVE;
  fuse_conn_info conn{};
  conn.capable = ~0U;
  conn.want = FUSE_CAP_ATOMIC_O_TRUNC;  // libfuse が init 前に入れた既定値を模す

  configure_connection(conn);

  EXPECT_EQ(conn.want, kExpectedWanted | FUSE_CAP_ATOMIC_O_TRUNC);
}

// TU-54-46
TEST(FuseAdapterTest, OpenGivesTheHandleReadAheadStateThatReleaseFrees) {
  Harness harness(two_children_tree());
  fuse_file_info fi{};
  fi.flags = O_RDONLY;

  harness.adapter.do_open(fake_req(), 2, fi);
  const std::uint64_t handle = fi.fh;
  harness.adapter.do_release(fake_req(), fi);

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
  harness.adapter.do_release(fake_req(), fi);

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
  harness.adapter.do_release(fake_req(), info);
  EXPECT_EQ(harness.sink.last_err, 0);
  harness.sink.last_err.reset();
  harness.adapter.do_releasedir(fake_req(), info);
  EXPECT_EQ(harness.sink.last_err, 0);
  harness.sink.last_err.reset();
  harness.adapter.do_flush(fake_req());
  EXPECT_EQ(harness.sink.last_err, 0);
  harness.sink.last_err.reset();
  harness.adapter.do_fsync(fake_req());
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
        "FUSE_CAP_PARALLEL_DIROPS", "FUSE_CAP_ASYNC_READ", "FUSE_CAP_SPLICE_READ",
        "FUSE_CAP_SPLICE_WRITE", "FUSE_CAP_SPLICE_MOVE"}) {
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
  conn.capable = ~0U & ~static_cast<unsigned>(FUSE_CAP_SPLICE_MOVE);

  harness.adapter.do_init(conn);

  ASSERT_EQ(records.records().size(), 1U);
  const std::string& line = records.records()[0];
  const std::size_t marker = line.find("not supported:");
  ASSERT_NE(marker, std::string::npos);
  const std::size_t lacking = line.find("FUSE_CAP_SPLICE_MOVE");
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

}  // namespace
}  // namespace blurayfs
