// Keeps translated modules that a newer translator would make the same. Behind each module's end stands a footer with
// a hash of the code it was made from, before the slow part of the work, and a checksum of the file.

#pragma once

#include <string>

namespace obs::recomp {

// Adds the footer to a finished module. `code_hash` is `Pe32Translator::code_hash`.
[[nodiscard]] bool seal_module(const std::string& path, const std::string& code_hash);

// Writes `from` to `to`, marked as made by this translator, if it is whole and was made from the same code.
[[nodiscard]] bool reuse_module(const std::string& from, const std::string& to, const std::string& code_hash);

}  // namespace obs::recomp
