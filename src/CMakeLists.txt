# 全ライブラリターゲットと実行バイナリを定義する。
#
# ターゲットの構成は architecture.md 「ビルドターゲット構成」に従う。
# ソースは file(GLOB) を使わず明示的に列挙する (repository-structure.md)。

# --- 共通基盤 -----------------------------------------------------------------
add_library(
  rurifs_common STATIC
  common/checksum.cpp
  common/error.cpp
  common/file_mode.cpp
  common/logger.cpp
  common/mount_table.cpp
  common/parse_failure.cpp
  common/posix_socket_calls.cpp
  common/result.cpp
  common/statistics.cpp
  common/types.cpp
  common/unmount_report.cpp
  common/version.cpp)

target_link_libraries(rurifs_common PUBLIC rurifs_compiler_options)
# 版の数字は project() の VERSION だけが持つ。
target_compile_definitions(rurifs_common PRIVATE RURIFS_VERSION="${PROJECT_VERSION}")

# --- ブロック / デバイス / UDF（M1・M2-a で実装するレイヤー） ------------------
add_library(
  rurifs_core STATIC
  block/block_cache.cpp
  block/chunk.cpp
  block/metadata_prefetcher.cpp
  block/read_order.cpp
  block/recorded_range_map.cpp
  block/retrying_block_reader.cpp
  device/cached_writes.cpp
  device/device_io_lock.cpp
  device/device_opener.cpp
  device/media_info.cpp
  device/media_probe.cpp
  device/optical_device.cpp
  device/posix_system_calls.cpp
  device/ready_waiter.cpp
  device/scsi_optical_device.cpp
  device/sense_data.cpp
  device/medium_watch.cpp
  device/recovered_blocks.cpp
  device/unit_attention_budget.cpp
  fs/attr_policy.cpp
  fs/dirty_layer.cpp
  fs/extent_edit.cpp
  fs/file_editor.cpp
  fs/journal_format.cpp
  fs/disc_state.cpp
  fs/journal_store.cpp
  fs/journal.cpp
  fs/journal_recovery.cpp
  fs/replay_selection.cpp
  fs/journal_replayer.cpp
  fs/namespace_editor.cpp
  fs/flush_failures.cpp
  fs/flush_plan.cpp
  fs/commit_load.cpp
  fs/flush_selection.cpp
  fs/flusher.cpp
  fs/file_system.cpp
  fs/metadata_tree.cpp
  fs/read_ahead.cpp
  fs/space_account.cpp
  fs/tree_writer.cpp
  fs/unrecorded_check.cpp
  fs/posix_acl.cpp
  fs/xattr_editor.cpp
  fs/xattr_view.cpp
  udf/allocation_descriptor_reader.cpp
  udf/byte_reader.cpp
  udf/crc_ccitt.cpp
  udf/descriptor.cpp
  udf/descriptor_writer.cpp
  udf/block_set.cpp
  udf/disc_layout.cpp
  udf/format_image.cpp
  udf/logical_formatter.cpp
  udf/metadata_committer.cpp
  udf/metadata_reads.cpp
  udf/directory_tree_builder.cpp
  udf/extended_attribute.cpp
  udf/extended_attribute_reader.cpp
  udf/format_support.cpp
  udf/block_placer.cpp
  udf/free_space.cpp
  udf/free_space_reader.cpp
  udf/track_space.cpp
  udf/icb_reader.cpp
  udf/journal_key.cpp
  udf/osta_compressed_unicode.cpp
  udf/partition_mapper.cpp
  udf/reclaim_candidates.cpp
  udf/pathname.cpp
  udf/tree_build_pipeline.cpp
  udf/volume_probe.cpp
  udf/xattr_mapper.cpp
  udf/xattr_space.cpp)

target_link_libraries(rurifs_core PUBLIC rurifs_common)

# --- FUSE レイヤー (F-01) ------------------------------------------------------
# libfuse3 をリンクするのはこのターゲットだけ (architecture.md「ビルドターゲット構成」)。
add_library(
  rurifs_fuse STATIC
  fuse/errno_map.cpp
  fuse/fuse_adapter.cpp
  fuse/mount_diagnostics.cpp
  fuse/mount_journal.cpp
  fuse/mount_lifecycle.cpp
  fuse/mount_options.cpp
  fuse/unmount_endpoint.cpp)

target_link_libraries(rurifs_fuse PUBLIC rurifs_core rurifs_common)
# PUBLIC: fuse_adapter.hpp が <fuse_lowlevel.h> を include するため、
# rurifs_fuse を消費する側 (rurifs_unit_test 等) にもインクルードパスが要る。
target_link_libraries(rurifs_fuse PUBLIC FUSE3::FUSE3)

# main.cpp は薄いラッパーに保つ。rurifs-dump と同じ形 (src/dump/main.cpp)。
add_executable(rurifs fuse/main.cpp device/make_device_opener.cpp)

target_link_libraries(rurifs PRIVATE rurifs_fuse)

# --- 解析 CLI のフロントエンド (F-11) -----------------------------------------
add_library(
  rurifs_dump_cli STATIC
  dump/capacity.cpp
  dump/descriptor_layout.cpp
  dump/dump_cli.cpp
  dump/json_reporter.cpp
  dump/json_writer.cpp
  dump/journal_report.cpp
  dump/reporter.cpp
  dump/text_reporter.cpp
  dump/tree_view.cpp)

target_link_libraries(rurifs_dump_cli PUBLIC rurifs_core)

# main.cpp は薄いラッパーに保つ。CLI の論理はすべて rurifs_dump_cli 側にあり、
# そちらはユニットテストへリンクされる。
add_executable(rurifs-dump dump/main.cpp device/make_device_opener.cpp)

target_link_libraries(rurifs-dump PRIVATE rurifs_dump_cli)

# --- フォーマットコマンドのフロントエンド (F-24) ------------------------------
add_library(rurifs_format_cli STATIC format/disc_formatter.cpp format/format_cli.cpp
                                       format/format_progress.cpp)

target_link_libraries(rurifs_format_cli PUBLIC rurifs_core)

add_executable(rurifs-format format/main.cpp device/make_device_opener.cpp)

target_link_libraries(rurifs-format PRIVATE rurifs_format_cli)

# --- アンマウントのコマンドのフロントエンド (F-37) ------------------------------
# 光ディスクを開かないので、rurifs_core も make_device_opener() もリンクしない。
add_library(rurifs_umount_cli STATIC umount/posix_umount_calls.cpp umount/umount_cli.cpp)

target_link_libraries(rurifs_umount_cli PUBLIC rurifs_common)

add_executable(rurifs-umount umount/main.cpp)

target_link_libraries(rurifs-umount PRIVATE rurifs_umount_cli)

# --- 仮想ディスクバックエンドとテスト用の実行バイナリ --------------------------
# 利用者向けの実行バイナリはリンクしない (architecture.md A-25)。テスト用の実行バイナリは
# 利用者向けと同じ main を使い、make_device_opener() の定義だけがこのライブラリのものになる。
if(BUILD_TESTING)
  add_library(
    rurifs_virtual_disc STATIC
    virtual_disc/drive_formatter.cpp
    virtual_disc/drive_write_buffer.cpp
    virtual_disc/image_buffer.cpp
    virtual_disc/image_device_opener.cpp
    virtual_disc/image_file.cpp
    virtual_disc/image_optical_device.cpp
    virtual_disc/make_device_opener.cpp
    virtual_disc/media_state_file.cpp)

  target_link_libraries(rurifs_virtual_disc PUBLIC rurifs_core)

  add_executable(rurifs_test_mount fuse/main.cpp)
  target_link_libraries(rurifs_test_mount PRIVATE rurifs_fuse rurifs_virtual_disc)

  add_executable(rurifs_test_dump dump/main.cpp)
  target_link_libraries(rurifs_test_dump PRIVATE rurifs_dump_cli rurifs_virtual_disc)

  add_executable(rurifs_test_format format/main.cpp)
  target_link_libraries(rurifs_test_format PRIVATE rurifs_format_cli rurifs_virtual_disc)
endif()
