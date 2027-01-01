#include <gtest/gtest.h>
#include <unistd.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>

#include "support/e2e/mounted_fixture.hpp"
#include "support/e2e/sha256_file.hpp"

namespace rurifs::e2e {
namespace {

constexpr std::uint64_t kImageBytes = std::uint64_t{550240} * 2048;
constexpr int kProfileBdRe = 67;

class ProductProgramTest : public testing::Test {
 protected:
  void SetUp() override {
    directory_ = std::filesystem::temp_directory_path() /
                 ("rurifs-e2e-product-" + std::to_string(::getpid()) + "-" +
                  testing::UnitTest::GetInstance()->current_test_info()->name());
    std::filesystem::create_directories(directory_ / "mnt");
    {
      std::ofstream stream(image(), std::ios::binary);
    }
    std::filesystem::resize_file(image(), kImageBytes);
    // テスト用の rurifs-format ならフォーマットする未フォーマットの BD-RE にする。
    // 利用者向けのプログラムが誤ってイメージを開いたとき、内容が変わって失敗させるため。
    std::ofstream state(image().string() + ".media", std::ios::binary);
    state << "rurifs-media-state 1\n"
          << "current_profile " << kProfileBdRe << "\n"
          << "disc_status 0\n"
             "last_track 1\n"
             "track_start 0\n"
             "track_size 0\n"
             "next_writable_address 0\n"
             "last_recorded_address 0\n"
             "next_writable_valid 0\n"
             "last_recorded_valid 0\n"
             "unrecorded_start -\n"
             "unrecorded_read zeros\n"
             "unrecorded_from_tracks 0\n"
             "pow_feature -\n"
             "last_session_state 0\n"
             "capacity_blocks -\n"
             "removable_medium_load -\n";
  }

  void TearDown() override {
    std::error_code code;
    std::filesystem::remove_all(directory_, code);
  }

  [[nodiscard]] std::filesystem::path image() const { return directory_ / "disc.img"; }
  [[nodiscard]] std::filesystem::path mountpoint() const { return directory_ / "mnt"; }

 private:
  std::filesystem::path directory_;
};

// TE-06-01
TEST_F(ProductProgramTest, RurifsDoesNotMountAnImageFile) {
  // When
  const ProcessResult result =
      run_program(RURIFS_PRODUCT_BINARY_PATH, {image().string(), mountpoint().string(), "-f"});

  // Then
  EXPECT_EQ(result.exit_code, 1);
  EXPECT_NE(result.stderr_output.find("not_block_device"), std::string::npos)
      << result.stderr_output;
}

// TE-06-02
TEST_F(ProductProgramTest, RurifsDumpDoesNotOpenAnImageFile) {
  // When
  const ProcessResult result = run_program(RURIFS_PRODUCT_DUMP_BINARY_PATH, {image().string()});

  // Then
  EXPECT_EQ(result.exit_code, 1);
  EXPECT_NE(result.stderr_output.find("not_block_device"), std::string::npos)
      << result.stderr_output;
}

// TE-06-03
TEST_F(ProductProgramTest, RurifsFormatLeavesAnImageFileUnchanged) {
  // Given
  const std::string before = sha256_of(image());

  // When
  const ProcessResult result = run_program(RURIFS_PRODUCT_FORMAT_BINARY_PATH, {image().string()});

  // Then
  EXPECT_EQ(result.exit_code, 1);
  EXPECT_EQ(sha256_of(image()), before);
}

}  // namespace
}  // namespace rurifs::e2e
