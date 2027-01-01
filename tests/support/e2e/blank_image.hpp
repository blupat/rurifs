// 未フォーマットの仮想ディスクのイメージと状態のファイルを作るE2Eテスト用の支援コード。
#ifndef RURIFS_TESTS_SUPPORT_E2E_BLANK_IMAGE_HPP
#define RURIFS_TESTS_SUPPORT_E2E_BLANK_IMAGE_HPP

#include <filesystem>
#include <string>

#include "support/e2e/mounted_fixture.hpp"

namespace rurifs::e2e {

inline constexpr int kProfileBdR = 65;
inline constexpr int kProfileBdRe = 67;

// 一時ディレクトリに、未フォーマット（Disc Status が Empty）の `profile` のイメージ
// （550,240 ブロックの疎なファイル）と状態のファイルを作り、デストラクタでディレクトリごと消す。
// `name` は一時ディレクトリの名前に入れ、同じプロセスの中のテストが互いに消し合わないようにする。
class BlankImage {
 public:
  BlankImage(int profile, const std::string& name);
  ~BlankImage();

  BlankImage(const BlankImage&) = delete;
  BlankImage& operator=(const BlankImage&) = delete;
  BlankImage(BlankImage&&) = delete;
  BlankImage& operator=(BlankImage&&) = delete;

  [[nodiscard]] std::filesystem::path path() const;

 private:
  std::filesystem::path directory_;
};

// テスト用の `rurifs-format` で `image` をフォーマットし、その結果を返す。
[[nodiscard]] ProcessResult format_image(const std::filesystem::path& image);

}  // namespace rurifs::e2e

#endif  // RURIFS_TESTS_SUPPORT_E2E_BLANK_IMAGE_HPP
