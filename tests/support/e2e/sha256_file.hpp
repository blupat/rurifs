#ifndef BLURAYFS_TESTS_SUPPORT_E2E_SHA256_FILE_HPP
#define BLURAYFS_TESTS_SUPPORT_E2E_SHA256_FILE_HPP

#include <filesystem>
#include <string>

namespace blurayfs::e2e {

// `sha256sum <path>` を起動し、先頭のハッシュ値だけを取り出す。起動や読み出しに
// 失敗した場合は空文字列を返す。`fork`/`execlp` で起動するため、`path` に
// シェルメタ文字が含まれていても安全である。
[[nodiscard]] std::string sha256_of(const std::filesystem::path& path);

}  // namespace blurayfs::e2e

#endif  // BLURAYFS_TESTS_SUPPORT_E2E_SHA256_FILE_HPP
