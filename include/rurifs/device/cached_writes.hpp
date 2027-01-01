#ifndef RURIFS_DEVICE_CACHED_WRITES_HPP
#define RURIFS_DEVICE_CACHED_WRITES_HPP

namespace rurifs {

class CachedWrites {
 public:
  void add() noexcept;
  [[nodiscard]] bool lose() noexcept;
  [[nodiscard]] bool settle() noexcept;

 private:
  bool has_writes_ = false;
  bool has_lost_ = false;
};

}  // namespace rurifs

#endif  // RURIFS_DEVICE_CACHED_WRITES_HPP
