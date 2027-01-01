// 読み書きできる仮想ディスクのイメージを作る E2E テスト用の支援コード。
#ifndef RURIFS_TESTS_SUPPORT_E2E_WRITABLE_IMAGE_HPP
#define RURIFS_TESTS_SUPPORT_E2E_WRITABLE_IMAGE_HPP

#include <gtest/gtest.h>

#include <filesystem>
#include <memory>
#include <string>

#include "support/e2e/blank_image.hpp"

namespace rurifs::e2e {

// ルートに `FILE.TXT` と `EXTERN.TXT` を持つ、`profile` の読み書きできるイメージ。
// BD-RE はテスト用のイメージ生成器の固定のツリーで、BD-R はフォーマットしてから
// 2 つのファイルを作ったものである。一時ディレクトリはデストラクタで消す。
class WritableImage {
 public:
  WritableImage(int profile, const std::string& name);
  ~WritableImage();

  WritableImage(const WritableImage&) = delete;
  WritableImage& operator=(const WritableImage&) = delete;
  WritableImage(WritableImage&&) = delete;
  WritableImage& operator=(WritableImage&&) = delete;

  // 作れなかったら false。
  [[nodiscard]] bool is_ready() const noexcept { return is_ready_; }
  [[nodiscard]] std::filesystem::path path() const;

 private:
  std::filesystem::path directory_;
  std::unique_ptr<BlankImage> blank_;
  bool is_ready_ = false;
};

// テスト名の末尾に付ける媒体の名前。
[[nodiscard]] std::string media_name(const ::testing::TestParamInfo<int>& info);

}  // namespace rurifs::e2e

#endif  // RURIFS_TESTS_SUPPORT_E2E_WRITABLE_IMAGE_HPP
