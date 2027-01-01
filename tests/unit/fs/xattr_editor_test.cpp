#include "rurifs/fs/xattr_editor.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "rurifs/common/error.hpp"
#include "rurifs/common/logger.hpp"
#include "rurifs/common/statistics.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/fs/attr_policy.hpp"
#include "rurifs/fs/posix_acl.hpp"
#include "rurifs/fs/request_context.hpp"
#include "rurifs/fs/xattr_view.hpp"
#include "support/fixture/flush_harness.hpp"
#include "support/fixture/recording_journal_sink.hpp"
#include "support/fixture/space_harness.hpp"
#include "support/fixture/writable_volume.hpp"

namespace rurifs {
namespace {

using fixture::MountedVolume;
using fixture::WritableVolume;

constexpr Ino kFileIno = fixture::kFileUniqueId + 2;
constexpr Ino kDirIno = fixture::kDirUniqueId + 2;
constexpr std::size_t kLargeValue = std::size_t{64} * 1024;

std::vector<std::byte> bytes_of(std::string_view text) {
  std::vector<std::byte> bytes;
  for (const char character : text) {
    bytes.push_back(static_cast<std::byte>(character));
  }
  return bytes;
}

std::vector<AclEntry> named_acl() {
  return {AclEntry{.tag = kAclUserObj, .permissions = 7, .id = 0},
          AclEntry{.tag = kAclUser, .permissions = 6, .id = 1000},
          AclEntry{.tag = kAclGroupObj, .permissions = 4, .id = 0},
          AclEntry{.tag = kAclMask, .permissions = 5, .id = 0},
          AclEntry{.tag = kAclOther, .permissions = 0, .id = 0}};
}

struct Editing {
  Editing()
      : mounted(fixture::prepared(volume)),
        harness(std::make_unique<fixture::Harness>(volume, std::move(*mounted))),
        editor(harness->source, harness->writer, harness->space, logger) {}

  [[nodiscard]] const Node* node(Ino ino) const {
    snapshot = harness->source.acquire();
    return snapshot.node(ino);
  }

  [[nodiscard]] std::optional<XattrEntry> entry(Ino ino, std::string_view name) const {
    const Node* found = node(ino);
    if (found == nullptr) {
      return std::nullopt;
    }
    for (const XattrEntry& stored : collect_xattrs(found->xattr_spaces(), logger)) {
      if (stored.name == name) {
        return stored;
      }
    }
    return std::nullopt;
  }

  [[nodiscard]] static std::optional<ErrorCode> code_of(const Result<void>& result) {
    const Error* error = result.error_if_failed();
    return error == nullptr ? std::nullopt : std::make_optional(error->code);
  }

  [[nodiscard]] bool succeeds(Ino ino, std::string_view name, std::span<const std::byte> value,
                              XattrSetMode mode = XattrSetMode::kAny) {
    const Result<void> set = editor.set(ino, name, value, mode);
    return set.error_if_failed() == nullptr;
  }

  WritableVolume volume;
  std::optional<MountedVolume> mounted;
  std::unique_ptr<fixture::Harness> harness;
  mutable Logger logger;
  XattrEditor editor;
  mutable Snapshot snapshot;
};

// TU-97-01
TEST(XattrEditorTest, SetsANewAttributeAndTheAttributeTime) {
  // Given
  Editing editing;
  const FileTime before = editing.node(kFileIno)->attr().times.attribute;

  // When
  const Result<void> set =
      editing.editor.set(kFileIno, "user.a", bytes_of("abc"), XattrSetMode::kAny);

  // Then
  ASSERT_EQ(set.error_if_failed(), nullptr);
  const std::optional<XattrEntry> stored = editing.entry(kFileIno, "user.a");
  ASSERT_TRUE(stored.has_value());
  EXPECT_EQ(stored->value, bytes_of("abc"));
  EXPECT_GT(editing.node(kFileIno)->attr().times.attribute, before);
}

// TU-97-02
TEST(XattrEditorTest, ReplacesTheValue) {
  // Given
  Editing editing;
  ASSERT_TRUE(editing.succeeds(kFileIno, "user.a", bytes_of("abc")));

  // When
  ASSERT_TRUE(editing.succeeds(kFileIno, "user.a", bytes_of("xyz")));

  // Then
  EXPECT_EQ(editing.entry(kFileIno, "user.a")->value, bytes_of("xyz"));
}

// TU-97-03
TEST(XattrEditorTest, RefusesToCreateAnExistingName) {
  // Given
  Editing editing;
  ASSERT_TRUE(editing.succeeds(kFileIno, "user.a", bytes_of("abc")));

  // When
  const Result<void> set =
      editing.editor.set(kFileIno, "user.a", bytes_of("x"), XattrSetMode::kCreate);

  // Then
  EXPECT_EQ(editing.code_of(set), ErrorCode::kExists);
}

// TU-97-04
TEST(XattrEditorTest, RefusesToReplaceAMissingName) {
  // Given
  Editing editing;

  // When
  const Result<void> set =
      editing.editor.set(kFileIno, "user.a", bytes_of("x"), XattrSetMode::kReplace);

  // Then
  EXPECT_EQ(editing.code_of(set), ErrorCode::kNoXattr);
}

// TU-97-05
TEST(XattrEditorTest, RemovesAnAttribute) {
  // Given
  Editing editing;
  ASSERT_TRUE(editing.succeeds(kFileIno, "user.a", bytes_of("abc")));

  // When
  const Result<void> removed = editing.editor.remove(kFileIno, "user.a");

  // Then
  ASSERT_EQ(removed.error_if_failed(), nullptr);
  EXPECT_FALSE(editing.entry(kFileIno, "user.a").has_value());
}

// TU-97-06
TEST(XattrEditorTest, RefusesToRemoveAMissingName) {
  // Given
  Editing editing;

  // When
  const Result<void> removed = editing.editor.remove(kFileIno, "user.a");

  // Then
  EXPECT_EQ(editing.code_of(removed), ErrorCode::kNoXattr);
}

// TU-97-07
TEST(XattrEditorTest, RefusesUdfNames) {
  Editing editing;
  const Result<void> set =
      editing.editor.set(kFileIno, "user.udf.x", bytes_of("x"), XattrSetMode::kAny);
  EXPECT_EQ(editing.code_of(set), ErrorCode::kPermissionDenied);
}

// TU-97-08
TEST(XattrEditorTest, RefusesALongName) {
  Editing editing;
  const std::string name = "user." + std::string(251, 'n');
  const Result<void> set = editing.editor.set(kFileIno, name, bytes_of("x"), XattrSetMode::kAny);
  EXPECT_EQ(editing.code_of(set), ErrorCode::kTooBig);
}

// TU-97-09
TEST(XattrEditorTest, RefusesALargeValue) {
  Editing editing;
  const std::vector<std::byte> value(kLargeValue + 1, std::byte{1});
  const Result<void> set = editing.editor.set(kFileIno, "user.a", value, XattrSetMode::kAny);
  EXPECT_EQ(editing.code_of(set), ErrorCode::kTooBig);
}

// TU-97-10
TEST(XattrEditorTest, RefusesTotalsBeyondThePerFileLimit) {
  // Given
  Editing editing;
  const std::vector<std::byte> value(kLargeValue, std::byte{1});
  ASSERT_TRUE(editing.succeeds(kFileIno, "user.a", value));
  ASSERT_TRUE(editing.succeeds(kFileIno, "user.b", value));
  ASSERT_TRUE(editing.succeeds(kFileIno, "user.c", value));

  // When
  const Result<void> set = editing.editor.set(kFileIno, "user.d", value, XattrSetMode::kAny);

  // Then
  EXPECT_EQ(editing.code_of(set), ErrorCode::kTooBig);
}

// TU-97-11
TEST(XattrEditorTest, RefusesAnUnsupportedNamespace) {
  Editing editing;
  const Result<void> set =
      editing.editor.set(kFileIno, "system.foo", bytes_of("x"), XattrSetMode::kAny);
  EXPECT_EQ(editing.code_of(set), ErrorCode::kNotSupported);
}

// TU-97-12
TEST(XattrEditorTest, RefusesAMissingInode) {
  Editing editing;
  const Result<void> set = editing.editor.set(999999, "user.a", bytes_of("x"), XattrSetMode::kAny);
  EXPECT_EQ(editing.code_of(set), ErrorCode::kNotFound);
}

// TU-97-13
TEST(XattrEditorTest, StoresAnAccessAclAndSyncsTheGroupBitsWithTheMask) {
  // Given
  Editing editing;
  const std::vector<std::byte> acl = encode_acl(named_acl());

  // When
  ASSERT_TRUE(editing.succeeds(kFileIno, kAccessAclName, acl));

  // Then
  EXPECT_TRUE(editing.entry(kFileIno, kAccessAclName).has_value());
  EXPECT_EQ(editing.node(kFileIno)->attr().mode & 0777U, 0750U);
}

// TU-97-14
TEST(XattrEditorTest, KeepsOnlyThePermissionBitsOfAnAclEquivalentToTheMode) {
  // Given
  Editing editing;
  const std::vector<std::byte> acl =
      encode_acl(std::vector<AclEntry>{AclEntry{.tag = kAclUserObj, .permissions = 7, .id = 0},
                                       AclEntry{.tag = kAclGroupObj, .permissions = 5, .id = 0},
                                       AclEntry{.tag = kAclOther, .permissions = 0, .id = 0}});

  // When
  ASSERT_TRUE(editing.succeeds(kFileIno, kAccessAclName, acl));

  // Then
  EXPECT_FALSE(editing.entry(kFileIno, kAccessAclName).has_value());
  EXPECT_EQ(editing.node(kFileIno)->attr().mode & 0777U, 0750U);
}

// TU-97-15
TEST(XattrEditorTest, RefusesAnInvalidAcl) {
  Editing editing;
  std::vector<std::byte> acl = encode_acl(named_acl());
  acl[0] = std::byte{1};
  const Result<void> set = editing.editor.set(kFileIno, kAccessAclName, acl, XattrSetMode::kAny);
  EXPECT_EQ(editing.code_of(set), ErrorCode::kInvalidOption);
}

// TU-97-16
TEST(XattrEditorTest, StoresADefaultAclOnADirectory) {
  Editing editing;
  ASSERT_TRUE(editing.succeeds(kDirIno, kDefaultAclName, encode_acl(named_acl())));
  EXPECT_TRUE(editing.entry(kDirIno, kDefaultAclName).has_value());
}

// TU-97-17
TEST(XattrEditorTest, PutsALargeValueInTheIcbSpace) {
  // Given
  Editing editing;
  const std::vector<std::byte> value(2048, std::byte{1});

  // When
  ASSERT_TRUE(editing.succeeds(kFileIno, "user.big", value));

  // Then
  const Node* node = editing.node(kFileIno);
  ASSERT_NE(node->xattr_spaces(), nullptr);
  EXPECT_FALSE(node->xattr_spaces()->icb.empty());
}

// TU-97-18
TEST(XattrEditorTest, RefusesAnIcbSpaceBeyondTheFreeBlocks) {
  // Given
  const fixture::Spaced spaced(0, 0);
  Logger logger;
  XattrEditor editor(spaced.harness->source, spaced.harness->writer, spaced.harness->space, logger);
  const std::vector<std::byte> value(2048, std::byte{1});

  // When
  const Result<void> set = editor.set(kFileIno, "user.big", value, XattrSetMode::kAny);

  // Then
  EXPECT_EQ(Editing::code_of(set), ErrorCode::kNoSpace);
}

// TU-97-19
TEST(XattrEditorTest, KeepsThePermissionBitsWhenTheAccessAclIsRemoved) {
  // Given
  Editing editing;
  ASSERT_TRUE(editing.succeeds(kFileIno, kAccessAclName, encode_acl(named_acl())));

  // When
  const Result<void> removed = editing.editor.remove(kFileIno, kAccessAclName);

  // Then
  ASSERT_EQ(removed.error_if_failed(), nullptr);
  EXPECT_EQ(editing.node(kFileIno)->attr().mode & 0777U, 0750U);
}

// TU-97-20
TEST(XattrEditorTest, CreatesAMissingName) {
  Editing editing;
  ASSERT_TRUE(editing.succeeds(kFileIno, "user.a", bytes_of("abc"), XattrSetMode::kCreate));
  EXPECT_TRUE(editing.entry(kFileIno, "user.a").has_value());
}

Node node_of(FileKind kind, FileContent content) {
  InodeAttr attr;
  attr.kind = kind;
  return {attr, {}, std::move(content), 0, false, nullptr};
}

// TU-97-21
TEST(XattrEditorTest, GivesNoRoomToASymlink) {
  EXPECT_EQ(attribute_room(node_of(FileKind::kSymlink, SymlinkTarget{"a"})), 0U);
}

// TU-97-22
TEST(XattrEditorTest, GivesNoRoomWhenEmbeddedDataFillsTheEntry) {
  EXPECT_EQ(attribute_room(node_of(FileKind::kRegular, EmbeddedData(1900))), 0U);
}

// TU-97-23
TEST(XattrEditorTest, LeavesRoomForTwoAllocationDescriptorsOfAFileWithExtents) {
  EXPECT_EQ(attribute_room(node_of(FileKind::kRegular, std::vector<FileExtent>{})), 1800U);
}

// TU-97-24
TEST(XattrEditorTest, RecordsTheNodeValueWithTheNewAttribute) {
  // Given
  Editing editing;
  fixture::RecordingJournalSink journal;
  editing.editor.set_journal(&journal);

  // When
  ASSERT_TRUE(editing.succeeds(kFileIno, "user.a", bytes_of("abc")));

  // Then
  const std::vector<NodeRecord> records = journal.of<NodeRecord>();
  ASSERT_EQ(records.size(), 1U);
  EXPECT_EQ(records[0].node.ino, kFileIno);
  EXPECT_EQ(records[0].node.spaces.embedded, editing.node(kFileIno)->xattr_spaces()->embedded);
  EXPECT_EQ(records[0].node.times.attribute, editing.node(kFileIno)->attr().times.attribute);
}

// TU-97-25
TEST(XattrEditorTest, RecordsNothingForARefusedChange) {
  // Given
  Editing editing;
  fixture::RecordingJournalSink journal;
  editing.editor.set_journal(&journal);

  // When
  const Result<void> removed = editing.editor.remove(kFileIno, "user.missing");

  // Then
  EXPECT_NE(removed.error_if_failed(), nullptr);
  EXPECT_TRUE(journal.records().empty());
}

// TU-97-26
TEST(XattrEditorTest, ReplaysTheRecordedNodeValue) {
  // Given
  Editing recorded;
  fixture::RecordingJournalSink journal;
  recorded.editor.set_journal(&journal);
  ASSERT_TRUE(recorded.succeeds(kFileIno, "user.a", bytes_of("abc")));
  Editing replayed;

  // When
  const Result<void> result = replayed.editor.replay(journal.of<NodeRecord>().back());

  // Then
  ASSERT_EQ(result.error_if_failed(), nullptr);
  EXPECT_EQ(replayed.entry(kFileIno, "user.a")->value, bytes_of("abc"));
  EXPECT_EQ(replayed.node(kFileIno)->attr().times.attribute,
            recorded.node(kFileIno)->attr().times.attribute);
}

// TU-97-27
TEST(XattrEditorTest, RefusesToReplayAMissingNode) {
  // Given
  Editing editing;
  NodeRecord record;
  record.node.ino = 999;

  // When
  const Result<void> result = editing.editor.replay(record);

  // Then
  EXPECT_EQ(Editing::code_of(result), ErrorCode::kNotFound);
}

// TU-97-28
TEST(XattrEditorTest, ReplaysANodeValueWithoutAttributes) {
  // Given
  Editing editing;
  ASSERT_TRUE(editing.succeeds(kFileIno, "user.a", bytes_of("abc")));
  NodeRecord record{.node = node_value_of(*editing.node(kFileIno))};
  record.node.spaces = ExtendedAttributeSpaces{};

  // When
  const Result<void> result = editing.editor.replay(record);

  // Then
  ASSERT_EQ(result.error_if_failed(), nullptr);
  EXPECT_EQ(editing.node(kFileIno)->xattr_spaces(), nullptr);
}

// TU-97-29
TEST(XattrEditorTest, ReplaysANodeValueWhoseAttributesAreOnlyInTheIcb) {
  // Given
  Editing editing;
  NodeRecord record{.node = node_value_of(*editing.node(kFileIno))};
  record.node.spaces = ExtendedAttributeSpaces{.embedded = {}, .icb = {std::byte{1}}};

  // When
  const Result<void> result = editing.editor.replay(record);

  // Then
  ASSERT_EQ(result.error_if_failed(), nullptr);
  ASSERT_NE(editing.node(kFileIno)->xattr_spaces(), nullptr);
  EXPECT_EQ(editing.node(kFileIno)->xattr_spaces()->icb, std::vector<std::byte>{std::byte{1}});
}

// TU-97-30
TEST(XattrEditorTest, CountsTheUnrecordedAttributesOfOtherFiles) {
  // Given
  const fixture::Spaced spaced(0, 2);
  Logger logger;
  XattrEditor editor(spaced.harness->source, spaced.harness->writer, spaced.harness->space, logger);
  const std::vector<std::byte> value(40'000, std::byte{1});
  ASSERT_FALSE(
      Editing::code_of(editor.set(kFileIno, "user.big", value, XattrSetMode::kAny)).has_value());

  // When
  const Result<void> set = editor.set(kRootIno, "user.big", value, XattrSetMode::kAny);

  // Then
  EXPECT_EQ(Editing::code_of(set), ErrorCode::kNoSpace);
}

// TU-97-31
TEST(XattrEditorTest, RemovesAnIcbAttributeWithoutSpace) {
  // Given
  const fixture::Spaced spaced(0, 2);
  Logger logger;
  XattrEditor editor(spaced.harness->source, spaced.harness->writer, spaced.harness->space, logger);
  const std::vector<std::byte> value(40'000, std::byte{1});
  ASSERT_FALSE(
      Editing::code_of(editor.set(kFileIno, "user.big", value, XattrSetMode::kAny)).has_value());

  // When
  const Result<void> removed = editor.remove(kFileIno, "user.big");

  // Then
  EXPECT_FALSE(Editing::code_of(removed).has_value());
}

// TU-97-32
TEST(XattrEditorTest, RefusesToRewriteAnIcbAttributeWithoutSpace) {
  // Given
  fixture::Spaced spaced(20);
  Logger logger;
  {
    XattrEditor editor(spaced.harness->source, spaced.harness->writer, spaced.harness->space,
                       logger);
    ASSERT_FALSE(Editing::code_of(editor.set(kFileIno, "user.big",
                                             std::vector<std::byte>(40'000, std::byte{1}),
                                             XattrSetMode::kAny))
                     .has_value());
  }
  ASSERT_TRUE(spaced.flushed());
  ASSERT_TRUE(spaced.reopened_with(0, 0));
  XattrEditor editor(spaced.harness->source, spaced.harness->writer, spaced.harness->space, logger);

  // When
  const Result<void> set = editor.set(
      kFileIno, "user.big", std::vector<std::byte>(40'000, std::byte{2}), XattrSetMode::kAny);

  // Then
  EXPECT_EQ(Editing::code_of(set), ErrorCode::kNoSpace);
}

// TU-97-33
TEST(XattrEditorTest, RefusesToReplayAGrownIcbAttributeWithoutSpace) {
  // Given
  const fixture::Spaced spaced(0, 0);
  Logger logger;
  XattrEditor editor(spaced.harness->source, spaced.harness->writer, spaced.harness->space, logger);
  NodeRecord record{.node = node_value_of(*spaced.harness->source.acquire().node(kFileIno))};
  record.node.spaces.icb = std::vector<std::byte>(40'000, std::byte{1});

  // When
  const Result<void> replayed = editor.replay(record);

  // Then
  EXPECT_EQ(Editing::code_of(replayed), ErrorCode::kNoSpace);
}

constexpr std::string_view kDosAttrib = "user.DOSATTRIB";

// TU-97-34
TEST(XattrEditorTest, CreatesDosAttributesOverTheSynthesizedValue) {
  // Given
  Editing editing;

  // When
  ASSERT_TRUE(editing.succeeds(kFileIno, kDosAttrib, bytes_of("abc"), XattrSetMode::kCreate));

  // Then
  const std::optional<XattrEntry> stored = editing.entry(kFileIno, kDosAttrib);
  ASSERT_TRUE(stored.has_value());
  EXPECT_EQ(stored->value, bytes_of("abc"));
}

// TU-97-35
TEST(XattrEditorTest, FindsNoSynthesizedDosAttributesToRemove) {
  // Given
  Editing editing;

  // When
  const Result<void> removed = editing.editor.remove(kFileIno, kDosAttrib);

  // Then
  EXPECT_EQ(Editing::code_of(removed), ErrorCode::kNoXattr);
}

// TU-97-36
TEST(XattrEditorTest, ReadsTheSynthesizedDosAttributesAfterRemovingTheRecordedOnes) {
  // Given
  Editing editing;
  ASSERT_TRUE(editing.succeeds(kFileIno, kDosAttrib, bytes_of("abc")));

  // When
  ASSERT_FALSE(Editing::code_of(editing.editor.remove(kFileIno, kDosAttrib)).has_value());

  // Then
  Statistics statistics;
  const XattrView view(*editing.node(kFileIno), RequestContext{.uid = 0,
                                                               .gid = 0,
                                                               .has_cap_sys_admin = false,
                                                               .attr_policy = AttrPolicy{},
                                                               .stats = statistics,
                                                               .log = editing.logger});
  std::vector<std::byte> buffer(64);
  const Result<std::size_t> read = view.get(kDosAttrib, buffer);
  ASSERT_NE(read.value_or_null(), nullptr);
  EXPECT_EQ(*read.value_or_null(), 24U);
}

// TU-97-37
TEST(XattrEditorTest, KeepsAFileHiddenWhenAnAttributeIsSet) {
  // Given
  Editing editing;
  fixture::hide_file(*editing.harness);

  // When
  ASSERT_TRUE(editing.succeeds(kFileIno, "user.a", bytes_of("abc")));

  // Then
  EXPECT_TRUE(editing.node(kFileIno)->attr().is_hidden);
}

// TU-97-38
TEST(XattrEditorTest, KeepsAFileHiddenWhenReplayingItsNodeValue) {
  // Given
  Editing editing;
  fixture::hide_file(*editing.harness);
  const NodeRecord record{.node = node_value_of(*editing.node(kFileIno))};

  // When
  const Result<void> replayed = editing.editor.replay(record);

  // Then
  ASSERT_EQ(replayed.error_if_failed(), nullptr);
  EXPECT_TRUE(editing.node(kFileIno)->attr().is_hidden);
}

}  // namespace
}  // namespace rurifs
