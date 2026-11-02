# テストターゲットを定義する。
#
# ユニットテストの実行ファイルは tests/unit/CMakeLists.txt が生成する。
# structural-coverage スキルが `<build>/tests/unit` 直下の `*_test` を探すため、
# ユニットテストはこのサブディレクトリに置く必要がある。
#
# 統合テストは tests/integration/CMakeLists.txt が生成する。構造化カバレッジの
# 測定対象から外すため、ユニットテストとは別のディレクトリへ出力する。

# --- 仮想ディスクイメージ生成器 ------------------------------------------------
# src/ に依存させない (repository-structure.md)。
# リンクするのは標準ライブラリのみで、blurayfs_* のどのターゲットも参照しない。
add_library(
  blurayfs_image_support STATIC
  support/image/icb_builder.cpp
  support/image/image_builder.cpp
  support/image/udf_crc.cpp
  support/image/udf_unicode.cpp)

target_include_directories(blurayfs_image_support
                           PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")

target_link_libraries(blurayfs_image_support PRIVATE blurayfs_compiler_options)

add_subdirectory(unit)
add_subdirectory(integration)
add_subdirectory(e2e)
