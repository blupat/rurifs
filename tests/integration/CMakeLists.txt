# 統合テストの実行ファイル。
#
# `<build>/tests/integration` へ出力するのは、structural-coverage スキルが
# `<build>/tests/unit` 直下だけを探すためである。構造カバレッジは
# ユニットテストからのみ測る (architecture.md の ADR A-16)。統合テストを
# 混ぜると、単体で届かない分岐が測定上は覆われたことになってしまう。

include(GoogleTest)

add_executable(rurifs_integration_test dump/format_test.cpp dump/tree_test.cpp
                                          dump/xattr_test.cpp)

target_link_libraries(
  rurifs_integration_test PRIVATE rurifs_dump_cli rurifs_virtual_disc rurifs_image_support
                                    GTest::gtest GTest::gtest_main)

gtest_discover_tests(rurifs_integration_test DISCOVERY_TIMEOUT 60)
