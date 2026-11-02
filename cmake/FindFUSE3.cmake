# libfuse3 の検出。
#
# Ubuntu の libfuse3-dev は CMake のパッケージ設定ファイルを配布せず、
# pkg-config 用の fuse3.pc のみを持つ。開発環境には pkg-config 実行体が
# 入っていないことがあるため (実測で確認済み)、pkg_check_modules に頼らず
# find_path / find_library で直接解決する (architecture.md「依存関係管理」
# の find_package 方針に従う)。
find_path(FUSE3_INCLUDE_DIR fuse_lowlevel.h PATH_SUFFIXES fuse3)
find_library(FUSE3_LIBRARY NAMES fuse3)

include(FindPackageHandleStandardArgs)
find_package_handle_standard_args(FUSE3 REQUIRED_VARS FUSE3_LIBRARY FUSE3_INCLUDE_DIR)

mark_as_advanced(FUSE3_INCLUDE_DIR FUSE3_LIBRARY)

if(FUSE3_FOUND AND NOT TARGET FUSE3::FUSE3)
  # fuse3.pc の Libs は "-lfuse3 -lpthread" (libfuse がスレッドを内部で使うため)。
  find_package(Threads REQUIRED)
  add_library(FUSE3::FUSE3 UNKNOWN IMPORTED)
  set_target_properties(
    FUSE3::FUSE3
    PROPERTIES IMPORTED_LOCATION "${FUSE3_LIBRARY}"
               INTERFACE_INCLUDE_DIRECTORIES "${FUSE3_INCLUDE_DIR}"
               INTERFACE_LINK_LIBRARIES Threads::Threads)
endif()
