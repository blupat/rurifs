#include <fcntl.h>
#include <gtest/gtest.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <regex>
#include <string>
#include <string_view>
#include <vector>

#include "support/e2e/blank_image.hpp"
#include "support/e2e/mounted_fixture.hpp"
#include "support/e2e/writable_image.hpp"

namespace rurifs::e2e {
namespace {

// 書き出しの 1 回目の WRITE(12) で止まるように、すぐに書き出させる設定
const std::vector<std::string> kFlushSoon{"-o", "flush_interval=1"};
const std::vector<std::string> kKillAtFirstWrite{"RURIFS_TEST_KILL_AFTER_WRITES=1"};

// 識別鍵の無い仮想ディスク（テスト用のイメージ生成器のもの）の LVID の ECC ブロックの LBA
constexpr std::string_view kKeylessLvidLba = "64";

std::string content_of_size(std::size_t size) {
  std::string content(size, '\0');
  for (std::size_t index = 0; index < size; ++index) {
    content[index] = static_cast<char>('a' + (index % 26));
  }
  return content;
}

const std::string kContent = content_of_size(std::size_t{100} * 1024);

// ファイルを作って書き、`syncs` なら fsync(2) する
bool written(const std::filesystem::path& path, const std::string& content, bool syncs) {
  const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (fd < 0) {
    return false;
  }
  const bool is_written =
      ::write(fd, content.data(), content.size()) == static_cast<::ssize_t>(content.size());
  const bool is_synced = !syncs || ::fsync(fd) == 0;
  return ::close(fd) == 0 && is_written && is_synced;
}

std::string read_all(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// テストごとのジャーナルの置き場所（E2E の支援コードがテストのプロセスごとに置く XDG_STATE_HOME
// の下）
std::filesystem::path journal_root_of(std::string name) {
  std::ranges::replace(name, '/', '-');
  const char* state = std::getenv("XDG_STATE_HOME");
  return std::filesystem::path(state == nullptr ? "" : state) / ("journal-" + name);
}

std::vector<std::string> entries_of(const std::filesystem::path& root) {
  std::vector<std::string> names;
  std::error_code ignored;
  for (const auto& entry : std::filesystem::directory_iterator(root, ignored)) {
    names.push_back(entry.path().filename().string());
  }
  std::ranges::sort(names);
  return names;
}

bool has_rejected(const std::vector<std::string>& names) {
  return std::ranges::any_of(
      names, [](const std::string& name) { return name.find(".rejected-") != std::string::npos; });
}

// テストの名前（テストごとの置き場所の名前に使う）
std::string test_name() { return ::testing::UnitTest::GetInstance()->current_test_info()->name(); }

// 置き場所を指定する引数を先頭に足す（後に書いた journal_dir が優先される）
std::vector<std::string> with_journal_dir(const std::filesystem::path& root,
                                          std::vector<std::string> args) {
  args.insert(args.begin(), {"-o", "journal_dir=" + root.string()});
  return args;
}

// `rurifs-dump --section=vds --format=json` の LVID の種類（0 = Open, 1 = Close）
std::string integrity_type_of(const std::filesystem::path& image) {
  const std::string command = std::string{RURIFS_DUMP_BINARY_PATH} +
                              " --section=vds --format=json '" + image.string() + "'";
  FILE* pipe = ::popen(command.c_str(), "r");
  if (pipe == nullptr) {
    return {};
  }
  std::string output;
  std::array<char, 4096> buffer{};
  while (::fgets(buffer.data(), static_cast<int>(buffer.size()), pipe) != nullptr) {
    output += buffer.data();
  }
  static_cast<void>(::pclose(pipe));
  std::smatch match;
  const std::regex type(R"re("integrity_type":\s*([0-9]+))re");
  return std::regex_search(output, match, type) ? match[1].str() : std::string{};
}

// フォーマットした（識別鍵のある）仮想ディスク
class JournalTest : public ::testing::TestWithParam<int> {
 protected:
  void SetUp() override {
    if (!fuse_device_available()) {
      GTEST_SKIP() << "/dev/fuse is not available";
    }
    std::string name{::testing::UnitTest::GetInstance()->current_test_info()->name()};
    std::ranges::replace(name, '/', '-');
    blank_ = std::make_unique<BlankImage>(GetParam(), "journal-" + name);
    ASSERT_EQ(format_image(blank_->path()).exit_code, 0);
    root_ = journal_root_of(test_name());
  }

  void TearDown() override {
    mounted_.reset();
    blank_.reset();
  }

  void mount(std::vector<std::string> args = {}, std::vector<std::string> environment = {}) {
    mounted_ = std::make_unique<MountedImage>(
        blank_->path(), with_journal_dir(root_, std::move(args)), std::move(environment));
  }

  [[nodiscard]] std::vector<std::string> journal_entries() const { return entries_of(root_); }

  [[nodiscard]] std::filesystem::path file(std::string_view name) const {
    return mounted_->mountpoint() / std::string{name};
  }

  // 書いて fsync(2) してから、デーモンを SIGKILL で止める
  void write_and_crash() {
    mount();
    ASSERT_TRUE(written(file("f"), kContent, true));
    ASSERT_TRUE(mounted_->kill());
  }

  std::unique_ptr<BlankImage> blank_;
  std::unique_ptr<MountedImage> mounted_;
  std::filesystem::path root_;
};

INSTANTIATE_TEST_SUITE_P(Media, JournalTest, ::testing::Values(kProfileBdRe, kProfileBdR),
                         media_name);

// TE-12-01
TEST_P(JournalTest, RecoversTheDataAfterACrashWhileRecording) {
  mount(kFlushSoon, kKillAtFirstWrite);
  ASSERT_TRUE(written(file("f"), kContent, false));
  ASSERT_TRUE(mounted_->wait_until_killed());

  mount();

  EXPECT_EQ(read_all(file("f")), kContent);
  EXPECT_EQ(mounted_->unmount(), 0);
}

// TE-12-02
TEST_P(JournalTest, RecoversTheDataSynchronizedBeforeACrash) {
  write_and_crash();

  mount();

  EXPECT_EQ(read_all(file("f")), kContent);
  EXPECT_EQ(mounted_->unmount(), 0);
}

// TE-12-03
TEST_P(JournalTest, RecoversTheDataAfterACrashWhileRecordingTheReplayedChanges) {
  write_and_crash();
  mount(kFlushSoon, kKillAtFirstWrite);
  ASSERT_TRUE(mounted_->wait_until_killed());

  mount();

  EXPECT_EQ(read_all(file("f")), kContent);
  EXPECT_EQ(mounted_->unmount(), 0);
}

// TE-12-04
TEST_P(JournalTest, DoesNotApplyTheJournalToADiscWithAnotherKey) {
  if (GetParam() == kProfileBdR) {
    GTEST_SKIP() << "a recorded BD-R cannot be formatted again";
  }
  write_and_crash();
  const std::vector<std::string> before = journal_entries();
  ASSERT_EQ(run_program(RURIFS_FORMAT_BINARY_PATH, {"--force", blank_->path().string()}).exit_code,
            0);

  mount();

  EXPECT_FALSE(std::filesystem::exists(file("f")));
  EXPECT_EQ(mounted_->unmount(), 0);
  EXPECT_EQ(journal_entries(), before);
}

// TE-12-05
TEST_P(JournalTest, RejectsTheJournalOfADiscWrittenAfterTheCrash) {
  write_and_crash();
  const std::filesystem::path other = root_.string() + "-other";
  mount({"-o", "journal_dir=" + other.string()});
  ASSERT_TRUE(written(file("g"), "g", false));
  ASSERT_EQ(mounted_->unmount(), 0);

  mount();

  EXPECT_FALSE(std::filesystem::exists(file("f")));
  EXPECT_TRUE(std::filesystem::exists(file("g")));
  EXPECT_EQ(mounted_->unmount(), 0);
  EXPECT_TRUE(has_rejected(journal_entries()));
}

// TE-12-08
TEST_P(JournalTest, RemovesTheJournalAndClosesTheLvidAtACleanUnmount) {
  mount();
  ASSERT_TRUE(written(file("f"), kContent, true));
  ASSERT_EQ(journal_entries().size(), 1U);

  EXPECT_EQ(mounted_->unmount(), 0);

  EXPECT_TRUE(journal_entries().empty());
  EXPECT_EQ(integrity_type_of(blank_->path()), "1");
}

// ジャーナルのディスクのログを壊す
void damage_journal(const std::filesystem::path& root) {
  const std::filesystem::path journal = root / entries_of(root).front();
  for (const std::string& name : entries_of(journal)) {
    if (name.starts_with("disc-")) {
      std::ofstream(journal / name, std::ios::trunc) << "damaged";
    }
  }
}

// TE-12-13
TEST_P(JournalTest, ExplainsADamagedJournalAndLeavesItAlone) {
  write_and_crash();
  mounted_.reset();
  damage_journal(root_);
  const std::vector<std::string> before = journal_entries();
  const std::filesystem::path mountpoint = root_.string() + "-mountpoint";
  std::filesystem::create_directories(mountpoint);

  const ProcessResult refused = run_rurifs(
      {blank_->path().string(), mountpoint.string(), "-f", "-o", "journal_dir=" + root_.string()});

  EXPECT_NE(refused.exit_code, 0);
  EXPECT_NE(refused.stderr_output.find("-o ro"), std::string::npos) << refused.stderr_output;
  EXPECT_NE(refused.stderr_output.find(root_.string()), std::string::npos) << refused.stderr_output;
  EXPECT_NE(refused.stderr_output.find("-o recovery=partial"), std::string::npos)
      << refused.stderr_output;
  EXPECT_EQ(journal_entries(), before);
}

// TE-12-14
TEST_P(JournalTest, MountsReadOnlyWithADamagedJournal) {
  write_and_crash();
  damage_journal(root_);
  const std::vector<std::string> before = journal_entries();

  mount({"-o", "ro"});

  EXPECT_FALSE(std::filesystem::exists(file("f")));
  EXPECT_EQ(mounted_->unmount(), 0);
  EXPECT_EQ(journal_entries(), before);
}

// 識別鍵の無い BD-RE（テスト用のイメージ生成器のもの）
class KeylessJournalTest : public ::testing::Test {
 protected:
  void SetUp() override {
    if (!fuse_device_available()) {
      GTEST_SKIP() << "/dev/fuse is not available";
    }
    std::string name{::testing::UnitTest::GetInstance()->current_test_info()->name()};
    image_ = std::make_unique<WritableImage>(kProfileBdRe, "keyless-" + name);
    ASSERT_TRUE(image_->is_ready());
    root_ = journal_root_of(test_name());
  }

  void TearDown() override {
    mounted_.reset();
    image_.reset();
  }

  void mount(std::vector<std::string> environment = {}) {
    mounted_ = std::make_unique<MountedImage>(image_->path(), with_journal_dir(root_, {}),
                                              std::move(environment));
  }

  [[nodiscard]] std::vector<std::string> journal_entries() const { return entries_of(root_); }

  [[nodiscard]] std::filesystem::path file(std::string_view name) const {
    return mounted_->mountpoint() / std::string{name};
  }

  std::unique_ptr<WritableImage> image_;
  std::unique_ptr<MountedImage> mounted_;
  std::filesystem::path root_;
};

// TE-12-06
TEST_F(KeylessJournalTest, RecordsTheKeyAtTheFirstChangeAndKeepsIt) {
  mount();
  ASSERT_TRUE(journal_entries().empty());
  ASSERT_TRUE(written(file("f"), kContent, true));
  const std::vector<std::string> first = journal_entries();
  ASSERT_EQ(mounted_->unmount(), 0);
  ASSERT_TRUE(journal_entries().empty());

  mount();
  ASSERT_TRUE(written(file("g"), "g", true));

  EXPECT_EQ(first.size(), 1U);
  EXPECT_EQ(journal_entries(), first);
  EXPECT_EQ(mounted_->unmount(), 0);
}

// TE-12-07
TEST_F(KeylessJournalTest, WritesWithoutAJournalWhenTheKeyCannotBeRecorded) {
  // 識別鍵の記録は LVID を Open にすることから始まる。その 2 回の試みを失敗させる
  mount({"RURIFS_TEST_FAIL_WRITE_LBA=" + std::string{kKeylessLvidLba},
         "RURIFS_TEST_FAIL_WRITE_COUNT=2"});

  ASSERT_TRUE(written(file("f"), kContent, true));

  EXPECT_TRUE(journal_entries().empty());
  EXPECT_EQ(mounted_->unmount(), 0);
  mount();
  EXPECT_EQ(read_all(file("f")), kContent);
  EXPECT_EQ(mounted_->unmount(), 0);
}

// 記録したディスクを控えておき、次の記録の途中で止めては、控えからやり直す
class StoppedDiscTest : public JournalTest {
 protected:
  [[nodiscard]] bool save_disc() const { return copy_disc(blank_->path(), saved()); }
  [[nodiscard]] bool restore_disc() const { return copy_disc(saved(), blank_->path()); }

 private:
  // 仮想ディスクはほとんどが穴なので、穴のままコピーする
  static bool copy_disc(const std::filesystem::path& from, const std::filesystem::path& to) {
    return run_program("/bin/cp", {"--sparse=always", from.string(), to.string()}).exit_code == 0 &&
           run_program("/bin/cp", {from.string() + ".media", to.string() + ".media"}).exit_code ==
               0;
  }

  [[nodiscard]] std::filesystem::path saved() const { return blank_->path().string() + ".saved"; }
};

// 名前の順に読むので、前は移動元が先に、後は移動先が先に読まれる
struct DirectoryMove {
  std::string from;
  std::string to;
};

class StoppedMoveTest : public StoppedDiscTest {
 protected:
  // `directory` を作り、ファイルを置いて、記録する。別々に記録したディレクトリの File Entry は、
  // 別の ECC ブロックにある
  void add_directory(const std::string& directory) {
    mount();
    std::filesystem::create_directory(file(directory));
    ASSERT_TRUE(written(file(directory) / "f", kContent, false));
    ASSERT_EQ(mounted_->unmount(), 0);
  }

  // 控えたディスクで `moves` を行い、アンマウントでの記録を `writes` 回目の書き込みで止める。
  // 止まらずに終わったか
  [[nodiscard]] bool finishes(const std::vector<DirectoryMove>& moves, int writes) {
    if (!restore_disc()) {
      ADD_FAILURE() << "cannot restore the disc";
      return true;
    }
    mount({}, {"RURIFS_TEST_KILL_AFTER_WRITES=" + std::to_string(writes)});
    for (const DirectoryMove& move : moves) {
      std::filesystem::rename(file(move.from), file(move.to));
    }
    static_cast<void>(::kill(mounted_->daemon_pid(), SIGTERM));
    return !mounted_->wait_until_killed();
  }

  // マウントし直すと `moves` が終わっていて、書き足したファイルが次のマウントでも読めるか
  void expect_recovered(const std::vector<DirectoryMove>& moves) {
    mount();
    expect_moved(moves);
    EXPECT_TRUE(written(file("after"), kContent, false));
    EXPECT_EQ(mounted_->unmount(), 0);

    mount();
    expect_moved(moves);
    EXPECT_EQ(read_all(file("after")), kContent);
    EXPECT_TRUE(written(file("again"), kContent, false));
    EXPECT_EQ(mounted_->unmount(), 0);
  }

 private:
  void expect_moved(const std::vector<DirectoryMove>& moves) const {
    for (const DirectoryMove& move : moves) {
      EXPECT_FALSE(std::filesystem::exists(file(move.from)));
      EXPECT_EQ(read_all(file(move.to) / "f"), kContent);
    }
  }
};

INSTANTIATE_TEST_SUITE_P(Media, StoppedMoveTest, ::testing::Values(kProfileBdRe, kProfileBdR),
                         media_name);

// TE-12-15
TEST_P(StoppedMoveTest, FinishesTheMoveWhereverTheRecordingStops) {
  for (const char* directory : {"a", "z", "a/first", "z/second"}) {
    ASSERT_NO_FATAL_FAILURE(add_directory(directory));
  }
  ASSERT_TRUE(save_disc());
  const std::vector<DirectoryMove> moves{{.from = "a/first", .to = "z/first"},
                                         {.from = "z/second", .to = "a/second"}};
  for (const DirectoryMove& move : moves) {
    bool is_finished = false;
    for (int writes = 1; !is_finished; ++writes) {
      SCOPED_TRACE(move.from + " at write " + std::to_string(writes));
      is_finished = finishes({move}, writes);

      expect_recovered({move});
    }
  }
}

// TE-12-16
TEST_P(StoppedMoveTest, FinishesSwappingAParentAndItsChildWhereverTheRecordingStops) {
  ASSERT_NO_FATAL_FAILURE(add_directory("a"));
  ASSERT_NO_FATAL_FAILURE(add_directory("a/b"));
  ASSERT_TRUE(save_disc());
  const std::vector<DirectoryMove> moves{{.from = "a/b", .to = "b"}, {.from = "a", .to = "b/a"}};
  bool is_finished = false;
  for (int writes = 1; !is_finished; ++writes) {
    SCOPED_TRACE("at write " + std::to_string(writes));
    is_finished = finishes(moves, writes);

    expect_recovered(moves);
  }
}

// 隙間の多いディスクに、ファイルを作る
class StoppedFillTest : public StoppedDiscTest {
 protected:
  static constexpr int kFiles = 800;
  static constexpr int kKeptEvery = 4;
  static constexpr int kNewFiles = 100;

  // 4 個に 3 個を消して、残したファイルの File Entry がある ECC ブロックに空きを作る
  void make_gaps() {
    mount();
    for (int index = 0; index < kFiles; ++index) {
      ASSERT_TRUE(written(file(kept_name(index)), content_of(index), false));
    }
    ASSERT_EQ(mounted_->unmount(), 0);
    mount();
    for (int index = 0; index < kFiles; ++index) {
      if (index % kKeptEvery != 0) {
        std::filesystem::remove(file(kept_name(index)));
      }
    }
    ASSERT_EQ(mounted_->unmount(), 0);
  }

  // 控えたディスクにファイルを作り、アンマウントでの記録を `writes` 回目の書き込みで止める。
  // 止まらずに終わったか
  [[nodiscard]] bool finishes(int writes) {
    if (!restore_disc()) {
      ADD_FAILURE() << "cannot restore the disc";
      return true;
    }
    mounted_ = std::make_unique<MountedImage>(
        blank_->path(), with_journal_dir(root_, {"-o", "log_level=debug"}),
        std::vector<std::string>{"RURIFS_TEST_KILL_AFTER_WRITES=" + std::to_string(writes)},
        log_path());
    for (int index = 0; index < kNewFiles; ++index) {
      EXPECT_TRUE(written(file(new_name(index)), content_of(index), false));
    }
    static_cast<void>(::kill(mounted_->daemon_pid(), SIGTERM));
    return !mounted_->wait_until_killed();
  }

  void expect_recovered() {
    mount();
    for (int index = 0; index < kFiles; index += kKeptEvery) {
      EXPECT_EQ(read_all(file(kept_name(index))), content_of(index));
    }
    for (int index = 0; index < kNewFiles; ++index) {
      EXPECT_EQ(read_all(file(new_name(index))), content_of(index));
    }
    EXPECT_EQ(mounted_->unmount(), 0);
  }

  // 最後のマウントが、隙間に入れたか
  [[nodiscard]] bool has_filled_gaps() const {
    const std::string log = read_all(log_path());
    return std::regex_search(log, std::regex{"filled_metadata_ecc_blocks=[1-9]"});
  }

 private:
  static std::string kept_name(int index) { return "kept" + std::to_string(index); }
  static std::string new_name(int index) { return "new" + std::to_string(index); }
  static std::string content_of(int index) { return "content of " + std::to_string(index); }
  [[nodiscard]] std::filesystem::path log_path() const { return blank_->path().string() + ".log"; }
};

INSTANTIATE_TEST_SUITE_P(Media, StoppedFillTest, ::testing::Values(kProfileBdRe), media_name);

// TE-12-17
TEST_P(StoppedFillTest, KeepsTheOtherFilesWhereverTheRecordingStops) {
  ASSERT_NO_FATAL_FAILURE(make_gaps());
  ASSERT_TRUE(save_disc());
  bool is_finished = false;
  for (int writes = 1; !is_finished; ++writes) {
    SCOPED_TRACE("at write " + std::to_string(writes));
    is_finished = finishes(writes);

    expect_recovered();
  }

  EXPECT_TRUE(has_filled_gaps());
}

// 離れた ECC ブロックにあるディレクトリを、隙間の多いディスクで変える
class StoppedChangeTest : public StoppedDiscTest {
 protected:
  static constexpr int kDirectories = 8;
  static constexpr int kFullEvery = 3;  // 3 つに 1 つのディレクトリからは消さず、空きを作らない
  static constexpr int kFiles = 124;
  static constexpr int kKeptEvery = 8;

  using Contents = std::map<std::string, std::string>;

  // ディレクトリを 1 つずつ記録し、中のファイルの多くを消す。消さないディレクトリの File Entry は
  // 空きの無い ECC ブロックにあるので、そこに作るファイルは別の ECC ブロックに置かれる
  void make_gaps() {
    for (int directory = 0; directory < kDirectories; ++directory) {
      mount();
      std::filesystem::create_directory(file(name_of(directory)));
      for (int index = 0; index < kFiles; ++index) {
        ASSERT_TRUE(written(file(kept(directory, index)), kept(directory, index), false));
      }
      ASSERT_EQ(mounted_->unmount(), 0);
    }
    mount();
    for (int directory = 0; directory < kDirectories; ++directory) {
      for (int index = 0; index < kFiles; ++index) {
        if (directory % kFullEvery != kFullEvery - 1 && index % kKeptEvery != 0) {
          std::filesystem::remove(file(kept(directory, index)));
        }
      }
    }
    before_ = contents();
    ASSERT_EQ(mounted_->unmount(), 0);
  }

  // どのディレクトリでも、ファイルを作り、置き換え、次のディレクトリへ移す。前のディレクトリの
  // ファイルを、作ったディレクトリへ移す
  void change() const {
    for (int directory = 0; directory < kDirectories; ++directory) {
      const std::string name = name_of(directory);
      EXPECT_TRUE(written(file(name + "/new"), "new " + name, false));
      EXPECT_TRUE(written(file(name + "/temporary"), "replaced " + name, false));
      std::filesystem::rename(file(name + "/temporary"), file(kept(directory, 0)));
      std::filesystem::rename(
          file(kept(directory, kKeptEvery)),
          file(name_of((directory + 1) % kDirectories) + "/moved" + std::to_string(directory)));
      std::filesystem::create_directory(file(name + "/made"));
      std::filesystem::rename(file(name_of((directory + kDirectories - 1) % kDirectories) +
                                   "/kept" + std::to_string(2 * kKeptEvery)),
                              file(name + "/made/moved"));
    }
  }

  // 控えたディスクを変え、アンマウントでの記録を `writes` 回目の書き込みで止める。止めるときに、
  // 同期していない ECC ブロックの `lost` を失う。止まらずに終わったか
  [[nodiscard]] bool finishes(int writes, const std::string& lost) {
    if (!restore_disc()) {
      ADD_FAILURE() << "cannot restore the disc";
      return true;
    }
    // 前の回のジャーナルは、コピーから戻したディスクには当てない
    for (const auto& entry : std::filesystem::directory_iterator(root_)) {
      std::filesystem::remove_all(entry.path());
    }
    mount({}, {"RURIFS_TEST_KILL_AFTER_WRITES=" + std::to_string(writes),
               "RURIFS_TEST_LOSE_UNSYNCED=" + lost});
    change();
    after_ = contents();
    static_cast<void>(::kill(mounted_->daemon_pid(), SIGTERM));
    return !mounted_->wait_until_killed();
  }

  // ジャーナルを当てずに読むと、どのファイルも変える前か後の中身で、変えていないファイルが残る
  void expect_old_or_new() {
    mounted_ = std::make_unique<MountedImage>(blank_->path(), std::vector<std::string>{"-o", "ro"});
    const Contents found = contents();
    for (const auto& [name, content] : found) {
      EXPECT_TRUE(is_in(before_, name, content) || is_in(after_, name, content)) << name;
    }
    for (const auto& [name, content] : before_) {
      EXPECT_TRUE(!is_in(after_, name, content) || is_in(found, name, content)) << name;
    }
    EXPECT_EQ(mounted_->unmount(), 0);
  }

  void expect_finished() {
    mount();
    EXPECT_EQ(contents(), after_);
    EXPECT_EQ(mounted_->unmount(), 0);
  }

 private:
  static std::string name_of(int directory) { return "d" + std::to_string(directory); }
  static std::string kept(int directory, int index) {
    return name_of(directory) + "/kept" + std::to_string(index);
  }
  static bool is_in(const Contents& contents, const std::string& name, const std::string& content) {
    const auto found = contents.find(name);
    return found != contents.end() && found->second == content;
  }

  [[nodiscard]] Contents contents() const {
    Contents found;
    const std::filesystem::path root = file("");
    for (const auto& entry : std::filesystem::recursive_directory_iterator(root)) {
      if (entry.is_regular_file()) {
        found.emplace(entry.path().lexically_relative(root).string(), read_all(entry.path()));
      }
    }
    return found;
  }

  Contents before_;
  Contents after_;
};

INSTANTIATE_TEST_SUITE_P(Media, StoppedChangeTest, ::testing::Values(kProfileBdRe), media_name);

// TE-12-18
TEST_P(StoppedChangeTest, KeepsEveryFileReadableWithoutTheJournal) {
  ASSERT_NO_FATAL_FAILURE(make_gaps());
  ASSERT_TRUE(save_disc());
  bool is_finished = false;
  for (int writes = 1; !is_finished; ++writes) {
    SCOPED_TRACE("at write " + std::to_string(writes));
    is_finished = finishes(writes, "");

    expect_old_or_new();
  }
}

// TE-12-19
TEST_P(StoppedChangeTest, KeepsEveryFileReadableWhenAPartOfTheLastWritesIsLost) {
  ASSERT_NO_FATAL_FAILURE(make_gaps());
  ASSERT_TRUE(save_disc());
  for (const char* lost : {"odd", "even"}) {
    bool is_finished = false;
    for (int writes = 1; !is_finished; ++writes) {
      SCOPED_TRACE(std::string(lost) + " at write " + std::to_string(writes));
      is_finished = finishes(writes, lost);

      expect_old_or_new();
      expect_finished();
    }
  }
}

}  // namespace
}  // namespace rurifs::e2e
