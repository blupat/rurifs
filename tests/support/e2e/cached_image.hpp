// E2Eテスト用の仮想ディスクイメージを `.cache/e2e-images/` へキャッシュする。
//
// `.cache/` は既にgitignore対象（clang-tidy / clangdのキャッシュ用）であり、
// 新規のgitignoreエントリを追加せずに済む。
#ifndef BLURAYFS_TESTS_SUPPORT_E2E_CACHED_IMAGE_HPP
#define BLURAYFS_TESTS_SUPPORT_E2E_CACHED_IMAGE_HPP

#include <cstddef>
#include <filesystem>
#include <functional>
#include <string_view>
#include <vector>

namespace blurayfs::e2e {

// `.cache/e2e-images/<name>.<revision>.img` が存在しなければ `generator()` を
// 呼んでバイト列を書き出す。存在すれば `generator()` を呼ばずに既存ファイルを
// そのまま使う。
//
// `revision` は呼び出し元が生成条件（分岐数・階層数・オプションの組など）から
// 作る短い文字列である。名前の一致だけで再利用の可否を決めると、生成器の
// パラメータを変えても古いキャッシュが使われ続けるため、条件そのものを
// ファイル名に含める。書き出し後、同じ `<name>.` で始まる他の revision の
// ファイルは削除する（`.cache/` に世代が積み上がらないようにする）。
//
// 生成器（`image::ImageBuilder`）の出力書式が変わる修正（生成パラメータが同じでも
// 出力バイト列が変わる場合）では、呼び出し元は `image::kGeneratorFormatVersion` を
// revision 文字列に含める。生成パラメータだけを条件に含めると、生成器自身の修正が
// 再生成条件に入らない。
//
// 書き出し先（または既存ファイル）のパスを返す。
[[nodiscard]] std::filesystem::path ensure_cached_image(
    std::string_view name, std::string_view revision,
    const std::function<std::vector<std::byte>()>& generator);

}  // namespace blurayfs::e2e

#endif  // BLURAYFS_TESTS_SUPPORT_E2E_CACHED_IMAGE_HPP
