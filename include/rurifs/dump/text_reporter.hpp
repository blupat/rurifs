#ifndef RURIFS_DUMP_TEXT_REPORTER_HPP
#define RURIFS_DUMP_TEXT_REPORTER_HPP

#include <ostream>

#include "rurifs/dump/reporter.hpp"

namespace rurifs {

class TextReporter final : public Reporter {
 public:
  explicit TextReporter(bool color) noexcept;

  void render(const DumpResult& result, const DumpOptions& options, std::ostream& out) override;

 private:
  bool color_;
};

}  // namespace rurifs

#endif  // RURIFS_DUMP_TEXT_REPORTER_HPP
