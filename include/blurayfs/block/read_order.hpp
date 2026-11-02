#ifndef BLURAYFS_BLOCK_READ_ORDER_HPP
#define BLURAYFS_BLOCK_READ_ORDER_HPP

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <set>

namespace blurayfs {

class ReadOrder {
 public:
  class Turn {
   public:
    Turn(const Turn&) = delete;
    Turn& operator=(const Turn&) = delete;
    Turn(Turn&&) = delete;
    Turn& operator=(Turn&&) = delete;
    ~Turn();

    void wait();

   private:
    friend class ReadOrder;
    Turn(ReadOrder& order, std::uint64_t ticket) noexcept;

    ReadOrder& order_;
    std::uint64_t ticket_;
  };

  ReadOrder() = default;
  ReadOrder(const ReadOrder&) = delete;
  ReadOrder& operator=(const ReadOrder&) = delete;
  ReadOrder(ReadOrder&&) = delete;
  ReadOrder& operator=(ReadOrder&&) = delete;
  ~ReadOrder() = default;

  [[nodiscard]] Turn begin();

  [[nodiscard]] std::size_t active() const;

 private:
  void wait_for(std::uint64_t ticket);
  void finish(std::uint64_t ticket);

  mutable std::mutex mutex_;
  std::condition_variable changed_;
  std::uint64_t next_ticket_ = 0;
  std::set<std::uint64_t> unfinished_;
};

}  // namespace blurayfs

#endif  // BLURAYFS_BLOCK_READ_ORDER_HPP
