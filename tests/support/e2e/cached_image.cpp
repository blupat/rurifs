#include "support/e2e/cached_image.hpp"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <system_error>

namespace blurayfs::e2e {
namespace {

std::filesystem::path cache_root() {
  return std::filesystem::path(BLURAYFS_SOURCE_DIR) / ".cache" / "e2e-images";
}

std::filesystem::path cached_image_path(std::string_view name, std::string_view revision) {
  return cache_root() / (std::string(name) + "." + std::string(revision) + ".img");
}

// `path` 以外の、同じ `name` を持つ他 revision のキャッシュファイルを削除する。
// 生成条件が変わるたびに `.cache/` へ世代が積み上がらないようにする。
void remove_other_revisions(std::string_view name, const std::filesystem::path& path) {
  const std::string prefix = std::string(name) + ".";
  std::error_code list_error;
  for (const auto& entry : std::filesystem::directory_iterator(cache_root(), list_error)) {
    if (entry.path() == path) {
      continue;
    }
    if (entry.path().filename().string().starts_with(prefix)) {
      std::error_code remove_error;
      std::filesystem::remove(entry.path(), remove_error);
    }
  }
}

}  // namespace

std::filesystem::path ensure_cached_image(
    std::string_view name, std::string_view revision,
    const std::function<std::vector<std::byte>()>& generator) {
  const std::filesystem::path path = cached_image_path(name, revision);
  if (std::filesystem::exists(path)) {
    return path;
  }

  std::filesystem::create_directories(path.parent_path());

  // 生成途中でプロセスが落ちても壊れたキャッシュを残さないよう、一時ファイルへ
  // 書き出してから rename する。`std::FILE*` を使うのは、`std::byte*` を
  // `const char*` へ変換する `reinterpret_cast`/`std::bit_cast` を避けるため
  // （`std::fwrite` の第1引数は `const void*` であり、暗黙変換で渡せる）。
  //
  // `fopen`/`fwrite`/`fclose`/`rename` の失敗は `.cache/` が書けない・容量不足
  // など環境側の失敗であり、書き手の誤りを検査する `assert` では扱わない
  // （`assert` は Release ビルド (`-DNDEBUG`) で消え、失敗を検出できなくなる）。
  const std::filesystem::path temp_path = path.string() + ".tmp";
  {
    const std::vector<std::byte> bytes = generator();
    std::FILE* file = std::fopen(temp_path.c_str(), "wb");
    if (file == nullptr) {
      throw std::runtime_error("failed to open " + temp_path.string() +
                               " for writing: " + std::strerror(errno));
    }
    const std::size_t written = std::fwrite(bytes.data(), 1, bytes.size(), file);
    if (written != bytes.size()) {
      std::fclose(file);
      throw std::runtime_error("failed to write " + temp_path.string() + ": wrote " +
                               std::to_string(written) + " of " + std::to_string(bytes.size()) +
                               " bytes");
    }
    if (std::fclose(file) != 0) {
      throw std::runtime_error("failed to close " + temp_path.string() + ": " +
                               std::strerror(errno));
    }
  }
  std::error_code error;
  std::filesystem::rename(temp_path, path, error);
  if (error) {
    throw std::runtime_error("failed to rename " + temp_path.string() + " to " + path.string() +
                             ": " + error.message());
  }
  remove_other_revisions(name, path);
  return path;
}

}  // namespace blurayfs::e2e
