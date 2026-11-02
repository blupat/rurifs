#ifndef BLURAYFS_DUMP_TEXT_REPORTER_HPP
#define BLURAYFS_DUMP_TEXT_REPORTER_HPP

#include <ostream>

#include "blurayfs/dump/reporter.hpp"

namespace blurayfs {

class TextReporter final : public Reporter {
 public:
  explicit TextReporter(bool color) noexcept;

  void render(const DumpResult& result, const DumpOptions& options, std::ostream& out) override;

 private:
  bool color_;
};

}  // namespace blurayfs

#endif  // BLURAYFS_DUMP_TEXT_REPORTER_HPP
