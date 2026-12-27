#include "module_reuse.h"

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string_view>
#include <system_error>

#include <llvm/ADT/StringExtras.h>
#include <llvm/Object/ELFObjectFile.h>
#include <llvm/Support/SHA1.h>

#include "obs/recomp/runtime.h"

namespace obs::recomp {
namespace {

constexpr std::string_view kMagic = "OBSPART1";
constexpr std::size_t kHashSize = 32U;
constexpr std::size_t kChecksumSize = 40U;
constexpr std::size_t kFooterSize = kMagic.size() + kHashSize + kChecksumSize;

std::string checksum(std::string_view bytes) {
    llvm::SHA1 sha;
    sha.update(llvm::StringRef(bytes.data(), bytes.size()));
    const auto digest = sha.final();
    return llvm::toHex(llvm::ArrayRef<std::uint8_t>(digest.data(), digest.size()), true);
}

std::optional<std::string> read_all(const std::string& path) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return std::nullopt;
    const std::streamoff size = f.tellg();
    if (size < 0) return std::nullopt;
    std::string bytes(static_cast<std::size_t>(size), '\0');
    f.seekg(0);
    if (!f.read(bytes.data(), static_cast<std::streamsize>(bytes.size()))) return std::nullopt;
    return bytes;
}

bool write_sealed(const std::string& path, std::string bytes, const std::string& code_hash) {
    if (code_hash.size() != kHashSize) return false;
    bytes += std::string(kMagic) + code_hash;
    bytes += checksum(bytes);
    std::error_code ec;
    std::filesystem::remove(path, ec);  // a module that was loaded is read-only
    std::ofstream f(path, std::ios::binary);
    f.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    f.close();
    return static_cast<bool>(f);
}

// Where the number of the translator is in the file.
std::optional<std::size_t> version_offset(const std::string& module) {
    auto file = llvm::object::ObjectFile::createObjectFile(llvm::MemoryBufferRef(module, "module"));
    if (!file) {
        llvm::consumeError(file.takeError());
        return std::nullopt;
    }
    const auto* elf = llvm::dyn_cast<llvm::object::ELF64LEObjectFile>(file->get());
    if (elf == nullptr) return std::nullopt;
    auto headers = elf->getELFFile().program_headers();
    if (!headers) {
        llvm::consumeError(headers.takeError());
        return std::nullopt;
    }
    for (const auto& symbol : elf->getDynamicSymbolIterators()) {
        auto name = symbol.getName();
        auto address = symbol.getAddress();
        const bool found = name && address && *name == "obs_translator_version";
        const std::uint64_t at = found ? *address : 0U;
        if (!name) llvm::consumeError(name.takeError());
        if (!address) llvm::consumeError(address.takeError());
        if (!found) continue;
        for (const auto& h : *headers) {
            if (h.p_type != llvm::ELF::PT_LOAD || at < h.p_vaddr || at + 4U > h.p_vaddr + h.p_filesz) continue;
            const std::uint64_t offset = at - h.p_vaddr + h.p_offset;
            if (offset + 4U <= module.size()) return static_cast<std::size_t>(offset);
        }
        return std::nullopt;
    }
    return std::nullopt;
}

}  // namespace

bool seal_module(const std::string& path, const std::string& code_hash) {
    auto bytes = read_all(path);
    return bytes && write_sealed(path, std::move(*bytes), code_hash);
}

bool reuse_module(const std::string& from, const std::string& to, const std::string& code_hash) {
    auto bytes = read_all(from);
    if (!bytes || bytes->size() <= kFooterSize) return false;
    const std::string_view all = *bytes;
    const std::size_t end = all.size() - kFooterSize;
    if (all.substr(end, kMagic.size()) != kMagic || all.substr(end + kMagic.size(), kHashSize) != code_hash ||
        all.substr(all.size() - kChecksumSize) != checksum(all.substr(0U, all.size() - kChecksumSize))) {
        return false;
    }
    bytes->resize(end);
    const auto version = version_offset(*bytes);
    if (!version) return false;
    std::memcpy(bytes->data() + *version, &kCurrentTranslator, sizeof(kCurrentTranslator));
    return write_sealed(to, std::move(*bytes), code_hash);
}

}  // namespace obs::recomp
