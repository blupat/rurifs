#include "blurayfs/block/retrying_block_reader.hpp"

#include <optional>
#include <source_location>
#include <string>
#include <thread>
#include <utility>

#include "blurayfs/device/sense_data.hpp"

namespace blurayfs {
namespace {

std::string hex_byte(std::uint8_t value) {
  constexpr std::string_view kDigits = "0123456789ABCDEF";
  std::string text = "0x";
  text.push_back(kDigits[(value >> 4U) & 0x0FU]);
  text.push_back(kDigits[value & 0x0FU]);
  return text;
}

std::chrono::milliseconds next_backoff(std::chrono::milliseconds current,
                                       std::chrono::milliseconds limit) noexcept {
  if (current < limit / 2) {
    return current * 2;
  }
  return limit;
}

std::optional<Result<BlockReadOutcome>> terminal_outcome(const Error& error) {
  if (error.sense.has_value() && is_blank_check(*error.sense)) {
    return Result<BlockReadOutcome>{BlockReadOutcome::unrecorded()};
  }
  return std::nullopt;
}

}  // namespace

void RetryingBlockReader::sleep_for(std::chrono::milliseconds duration) {
  std::this_thread::sleep_for(duration);
}

RetryingBlockReader::RetryingBlockReader(Statistics& statistics, Logger& logger, Config config,
                                         Sleeper sleeper)
    : statistics_(statistics), logger_(logger), config_(config), sleeper_(sleeper) {}

void RetryingBlockReader::log_failure(Lba lba, const Error& error) const {
  // `enabled()` で囲まない。`kError` は最も低いレベルであり、どの設定でも出力対象に
  // なる。整形を飛ばせることがないため、囲んでも分岐が増えるだけである。
  std::string message = "block read failed at lba ";
  message.append(std::to_string(lba));
  message.append(": ");
  message.append(to_string(error.code));
  if (error.sense.has_value()) {
    message.append(" (sk=");
    message.append(hex_byte(error.sense->sense_key));
    message.append(" asc=");
    message.append(hex_byte(error.sense->asc));
    message.append(" ascq=");
    message.append(hex_byte(error.sense->ascq));
    message.push_back(')');
  }
  logger_.log(LogLevel::kError, std::source_location::current(), message);
}

Result<BlockReadOutcome> RetryingBlockReader::read(DeviceSession& session, Lba lba,
                                                   std::uint16_t block_count,
                                                   std::span<std::byte> out) {
  std::chrono::milliseconds backoff = config_.initial_backoff;

  for (std::uint32_t attempt = 0;; ++attempt) {
    Result<std::size_t> transferred = session.read10(lba, block_count, out);
    const std::size_t* value = transferred.value_or_null();
    if (value != nullptr) {
      return BlockReadOutcome::recorded(*value);
    }

    const Error& error = *transferred.error_if_failed();
    std::optional<Result<BlockReadOutcome>> terminal = terminal_outcome(error);
    if (terminal.has_value()) {
      return std::move(*terminal);
    }

    log_failure(lba, error);
    if (attempt >= config_.retry_limit) {
      return error;
    }
    // 最後の失敗の後は待たない。待ってから返しても結果は変わらない。
    sleeper_(backoff);
    backoff = next_backoff(backoff, config_.max_backoff);
    add_counter(statistics_.retries, 1);
  }
}

}  // namespace blurayfs
