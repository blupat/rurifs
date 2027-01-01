#ifndef RURIFS_VIRTUAL_DISC_IMAGE_OPTICAL_DEVICE_HPP
#define RURIFS_VIRTUAL_DISC_IMAGE_OPTICAL_DEVICE_HPP

#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "rurifs/common/error.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/device/optical_device.hpp"
#include "rurifs/virtual_disc/drive_formatter.hpp"
#include "rurifs/virtual_disc/drive_write_buffer.hpp"
#include "rurifs/virtual_disc/image_buffer.hpp"

namespace rurifs {

struct InjectionRule {
  std::optional<std::uint8_t> opcode;
  std::optional<Lba> lba;
  std::uint32_t skip_count = 0;
  std::uint32_t fire_count = 1;
  SenseData sense;
  bool loses_write = false;
  std::optional<std::uint8_t> reported_by = std::nullopt;

  [[nodiscard]] bool matches(std::uint8_t command_opcode,
                             std::optional<Lba> command_lba) const noexcept;
};

struct TrackProfile {
  std::uint16_t session = 1;
  Lba start = 0;
  std::uint64_t size = 0;
  Lba next_writable_address = 0;
  Lba last_recorded_address = 0;
  bool next_writable_valid = false;
  bool last_recorded_valid = false;
  std::uint64_t free_blocks = 0;
};

struct RealTimeStreaming {
  bool current = true;
  bool stream_writing = true;
};

struct MediaProfile {
  enum class UnrecordedRead : std::uint8_t {
    kBlankCheck,
    kZeros,
  };

  std::uint16_t current_profile = 0x0043;
  std::uint8_t disc_status = 2;
  std::uint16_t last_track = 1;
  Lba track_start = 0;
  std::uint64_t track_size = 0;
  Lba next_writable_address = 0;
  Lba last_recorded_address = 0;
  bool next_writable_valid = false;
  bool last_recorded_valid = false;

  std::optional<Lba> unrecorded_start;

  UnrecordedRead unrecorded_read = UnrecordedRead::kBlankCheck;

  bool unrecorded_from_tracks = false;

  std::optional<bool> pow_feature = std::nullopt;

  std::vector<TrackProfile> tracks;

  std::uint8_t last_session_state = 3;

  std::optional<std::uint64_t> capacity_blocks = std::nullopt;

  std::optional<bool> removable_medium_load = std::nullopt;

  std::optional<bool> bd_write_feature = std::nullopt;

  bool bd_write_svnr = false;

  std::optional<RealTimeStreaming> real_time_streaming = std::nullopt;
};

class RecordSink {
 public:
  virtual ~RecordSink() = default;

  [[nodiscard]] virtual Result<void> recorded(Lba start, std::span<const std::byte> data,
                                              const MediaProfile& media) = 0;
};

// 止めるときに失う、SYNCHRONIZE CACHE していない ECC ブロック（番号が奇数か偶数のもの）
enum class UnsyncedLoss : std::uint8_t { kNone, kOdd, kEven };

class ImageOpticalDevice final : public OpticalDevice {
 public:
  struct Config {
    std::uint32_t max_transfer_blocks = 128;

    MediaProfile media;

    std::uint32_t format_polls = 2;

    std::optional<SenseData> format_failure = std::nullopt;

    std::chrono::milliseconds write_delay{0};

    // あれば、その回数の WRITE(12) を受け付けた後にプロセスを SIGKILL で止める（E2E テストが
    // 異常終了を作る。テスト用のプログラムだけが使う）
    std::optional<std::uint64_t> kill_after_writes = std::nullopt;

    int (*raise_signal)(int) = &::raise;
  };

  explicit ImageOpticalDevice(std::vector<std::byte> image);
  ImageOpticalDevice(std::vector<std::byte> image, Config config);
  ImageOpticalDevice(ImageBuffer image, Config config);
  ImageOpticalDevice(std::uint64_t total_blocks, Config config);

  Result<CommandOutcome> execute(std::span<const std::byte> cdb, DataBuffer& data,
                                 std::chrono::milliseconds timeout) override;

  [[nodiscard]] DeviceCapabilities capabilities() const override;

  void add_injection_rule(InjectionRule rule);

  // kill_after_writes で止めるときに、ドライブのキャッシュの内容の一部が失われたことにする
  void set_unsynced_loss(UnsyncedLoss loss) noexcept;

  void inject_read_error(Lba lba, SenseData sense);

  void attach_record_sink(std::unique_ptr<RecordSink> sink);

  [[nodiscard]] std::span<const Lba> streamed_writes() const noexcept;
  [[nodiscard]] std::span<const Lba> vnr_writes() const noexcept;

 private:
  struct InjectionState {
    InjectionRule rule;
    std::uint32_t seen = 0;

    [[nodiscard]] bool should_fire() noexcept;
  };

  struct LostWrite {
    SenseData sense;
    std::optional<std::uint8_t> reported_by;
  };

  struct CopyPlacement {
    Lba source = 0;
    Lba destination = 0;
  };

  [[nodiscard]] std::optional<InjectionRule> take_matching_injection(
      std::uint8_t opcode, std::optional<Lba> command_lba) noexcept;
  [[nodiscard]] std::optional<SenseData> take_lost_write_report(std::uint8_t opcode) noexcept;

  [[nodiscard]] CommandOutcome dispatch(std::uint8_t opcode, std::span<const std::byte> cdb,
                                        DataBuffer& data);
  [[nodiscard]] CommandOutcome execute_read_capacity(DataBuffer& data) const;
  [[nodiscard]] CommandOutcome execute_read10(std::span<const std::byte> cdb,
                                              DataBuffer& data) const;
  [[nodiscard]] CommandOutcome execute_get_configuration(std::span<const std::byte> cdb,
                                                         DataBuffer& data) const;
  [[nodiscard]] CommandOutcome execute_read_disc_information(std::span<const std::byte> cdb,
                                                             DataBuffer& data) const;
  [[nodiscard]] static CommandOutcome execute_start_stop_unit(std::span<const std::byte> cdb);
  [[nodiscard]] static CommandOutcome execute_prevent_allow(std::span<const std::byte> cdb);
  [[nodiscard]] CommandOutcome execute_write12(std::span<const std::byte> cdb,
                                               const DataBuffer& data);
  [[nodiscard]] CommandOutcome execute_synchronize_cache(std::span<const std::byte> cdb);
  [[nodiscard]] CommandOutcome execute_reserve_track(std::span<const std::byte> cdb);
  [[nodiscard]] bool record_media_state();
  [[nodiscard]] CommandOutcome execute_format_unit(std::span<const std::byte> cdb,
                                                   const DataBuffer& data);
  [[nodiscard]] CommandOutcome execute_request_sense(std::span<const std::byte> cdb,
                                                     DataBuffer& data);
  [[nodiscard]] CommandOutcome execute_read_format_capacities(std::span<const std::byte> cdb,
                                                              DataBuffer& data) const;
  [[nodiscard]] bool complete_format();
  [[nodiscard]] bool needs_format() const noexcept;
  [[nodiscard]] std::byte capacity_descriptor_type() const noexcept;
  [[nodiscard]] bool has_closed_session() const noexcept;
  [[nodiscard]] bool is_bd_write_current() const noexcept;
  [[nodiscard]] bool accepts_streaming() const noexcept;
  [[nodiscard]] bool refuses_streaming(std::span<const std::byte> cdb) const noexcept;
  [[nodiscard]] bool refuses_vnr(std::span<const std::byte> cdb) const noexcept;

  [[nodiscard]] std::optional<std::size_t> appendable_track(
      Lba lba, std::uint32_t block_count) const noexcept;
  void stop_after_accepted_write();
  [[nodiscard]] bool record_write(const std::optional<std::vector<CopyPlacement>>& copies, Lba lba,
                                  std::span<const std::byte> data);
  [[nodiscard]] bool accept_bd_r_write(Lba lba, std::uint32_t block_count,
                                       std::optional<std::vector<CopyPlacement>>& copies);
  [[nodiscard]] std::optional<std::vector<CopyPlacement>> copy_positions(
      Lba lba, std::uint32_t block_count) const;
  [[nodiscard]] static std::optional<std::vector<CopyPlacement>> place_copies(
      std::span<const TrackProfile> tracks, std::size_t from, Lba lba, std::uint32_t block_count);
  [[nodiscard]] bool overwrite(std::span<const CopyPlacement> copies, Lba lba,
                               std::span<const std::byte> data);
  [[nodiscard]] bool record_copy(const CopyPlacement& placement);
  [[nodiscard]] bool record(const BufferedExtent& extent, std::span<const BufferedExtent> waiting);
  static void advance_next_writable(TrackProfile& track, Lba next) noexcept;
  [[nodiscard]] bool is_sequential() const noexcept;
  [[nodiscard]] CommandOutcome execute_read_track_information(std::span<const std::byte> cdb,
                                                              DataBuffer& data) const;

  [[nodiscard]] MediaProfile media_to_record(std::span<const BufferedExtent> waiting) const;
  static void rewind_next_writable(MediaProfile& media, Lba lba) noexcept;
  [[nodiscard]] bool is_unrecorded(Lba lba) const noexcept;
  [[nodiscard]] static bool is_unrecorded_in_track(const TrackProfile& track, Lba lba) noexcept;
  [[nodiscard]] bool touches_unrecorded(Lba lba, std::uint32_t block_count) const noexcept;
  void clear_unrecorded(Lba lba, std::span<std::byte> buffer) const noexcept;

  [[nodiscard]] std::uint64_t total_blocks() const noexcept;

  [[nodiscard]] TrackProfile track_profile(std::uint32_t track) const noexcept;

  void keep_unsynced(Lba lba, std::uint32_t block_count);
  void lose_unsynced();

  ImageBuffer image_;
  Config config_;
  UnsyncedLoss unsynced_loss_ = UnsyncedLoss::kNone;
  std::map<Lba, std::vector<std::byte>> unsynced_;  // 同期していない ECC ブロックの、書く前の中身
  std::uint64_t accepted_writes_ = 0;  // 受け付けた WRITE(12) の数（kill_after_writes に使う）
  std::vector<InjectionState> rules_;
  std::optional<LostWrite> lost_write_;
  DriveWriteBuffer write_buffer_;
  std::unique_ptr<RecordSink> record_sink_;
  DriveFormatter formatter_;
  std::vector<Lba> streamed_writes_;
  std::vector<Lba> vnr_writes_;
};

}  // namespace rurifs

#endif  // RURIFS_VIRTUAL_DISC_IMAGE_OPTICAL_DEVICE_HPP
