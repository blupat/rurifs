# 全ライブラリターゲットと実行バイナリを定義する。
#
# ターゲットの構成は architecture.md 「ビルドターゲット構成」に従う。
# ソースは file(GLOB) を使わず明示的に列挙する (repository-structure.md)。

# --- 共通基盤 -----------------------------------------------------------------
add_library(
  blurayfs_common STATIC
  common/error.cpp
  common/file_mode.cpp
  common/logger.cpp
  common/parse_failure.cpp
  common/result.cpp
  common/statistics.cpp
  common/types.cpp
  common/version.cpp)

target_link_libraries(blurayfs_common PUBLIC blurayfs_compiler_options)
# 版の数字は project() の VERSION だけが持つ。
target_compile_definitions(blurayfs_common PRIVATE BLURAYFS_VERSION="${PROJECT_VERSION}")

# --- ブロック / デバイス / UDF（M1・M2-a で実装するレイヤー） ------------------
add_library(
  blurayfs_core STATIC
  block/block_cache.cpp
  block/chunk.cpp
  block/metadata_prefetcher.cpp
  block/read_order.cpp
  block/recorded_range_map.cpp
  block/retrying_block_reader.cpp
  device/device_io_lock.cpp
  device/image_optical_device.cpp
  device/media_info.cpp
  device/media_probe.cpp
  device/optical_device.cpp
  device/posix_system_calls.cpp
  device/ready_waiter.cpp
  device/scsi_optical_device.cpp
  device/sense_data.cpp
  device/medium_watch.cpp
  device/unit_attention_budget.cpp
  fs/attr_policy.cpp
  fs/file_system.cpp
  fs/metadata_tree.cpp
  fs/read_ahead.cpp
  fs/unrecorded_check.cpp
  fs/xattr_view.cpp
  udf/allocation_descriptor_reader.cpp
  udf/byte_reader.cpp
  udf/crc_ccitt.cpp
  udf/descriptor.cpp
  udf/directory_tree_builder.cpp
  udf/extended_attribute.cpp
  udf/extended_attribute_reader.cpp
  udf/format_support.cpp
  udf/icb_reader.cpp
  udf/osta_compressed_unicode.cpp
  udf/partition_mapper.cpp
  udf/pathname.cpp
  udf/tree_build_pipeline.cpp
  udf/volume_probe.cpp
  udf/xattr_mapper.cpp)

target_link_libraries(blurayfs_core PUBLIC blurayfs_common)

# --- FUSE レイヤー (F-01) ------------------------------------------------------
# libfuse3 をリンクするのはこのターゲットだけ (architecture.md「ビルドターゲット構成」)。
add_library(
  blurayfs_fuse STATIC
  fuse/errno_map.cpp
  fuse/fuse_adapter.cpp
  fuse/mount_diagnostics.cpp
  fuse/mount_lifecycle.cpp
  fuse/mount_options.cpp)

target_link_libraries(blurayfs_fuse PUBLIC blurayfs_core blurayfs_common)
# PUBLIC: fuse_adapter.hpp が <fuse_lowlevel.h> を include するため、
# blurayfs_fuse を消費する側 (blurayfs_unit_test 等) にもインクルードパスが要る。
target_link_libraries(blurayfs_fuse PUBLIC FUSE3::FUSE3)

# main.cpp は薄いラッパーに保つ。blurayfs-dump と同じ形 (src/dump/main.cpp)。
add_executable(blurayfs fuse/main.cpp)

target_link_libraries(blurayfs PRIVATE blurayfs_fuse)

# --- 解析 CLI のフロントエンド (F-11) -----------------------------------------
add_library(
  blurayfs_dump_cli STATIC
  dump/descriptor_layout.cpp
  dump/dump_cli.cpp
  dump/json_reporter.cpp
  dump/json_writer.cpp
  dump/reporter.cpp
  dump/text_reporter.cpp
  dump/tree_view.cpp)

target_link_libraries(blurayfs_dump_cli PUBLIC blurayfs_core)

# main.cpp は薄いラッパーに保つ。CLI の論理はすべて blurayfs_dump_cli 側にあり、
# そちらはユニットテストへリンクされる。
add_executable(blurayfs-dump dump/main.cpp)

target_link_libraries(blurayfs-dump PRIVATE blurayfs_dump_cli)
