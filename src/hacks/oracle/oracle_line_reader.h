#ifndef YAZE_HACKS_ORACLE_ORACLE_LINE_READER_H
#define YAZE_HACKS_ORACLE_ORACLE_LINE_READER_H

#include <istream>
#include <string>

namespace yaze::hacks::oracle {

// Strips a single trailing carriage return ('\r'), if present, so CRLF line
// endings produce the same line text as LF across POSIX and Windows.
inline void StripTrailingCr(std::string* line) {
  if (line != nullptr && !line->empty() && line->back() == '\r') {
    line->pop_back();
  }
}

// Reads one line from `in` into `line` like std::getline and strips at most
// one trailing '\r'.
inline std::istream& GetLineStrippingCr(std::istream& in, std::string& line) {
  if (std::getline(in, line)) {
    StripTrailingCr(&line);
  }
  return in;
}

}  // namespace yaze::hacks::oracle

#endif  // YAZE_HACKS_ORACLE_ORACLE_LINE_READER_H
