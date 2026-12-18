#include "rendering/shaders/ShaderPatch.h"

#include <cstring>
#include <optional>

namespace cosmos::shaders {
namespace {
std::uint64_t fnv(std::span<const std::uint8_t> data) {
    std::uint64_t value = 0xCBF29CE484222325;
    for (const auto byte : data) value = (value ^ byte) * 0x100000001B3;
    return value;
}

template <class T>
std::optional<T> read(std::span<const std::uint8_t> data, std::size_t at) {
    if (at > data.size() || data.size() - at < sizeof(T)) return std::nullopt;
    T value;
    std::memcpy(&value, data.data() + at, sizeof(T));
    return value;
}

void writeSize(std::vector<std::uint8_t>& data, std::size_t at, std::uint32_t value) { std::memcpy(data.data() + at, &value, sizeof(value)); }

// The bytecode inside a bgfx fragment shader that starts at `at`: "FSH" 5, u32 interface hash,
// u16 uniform count, uniforms (u8 name length, name, 6 bytes), then u32 size and the bytecode.
struct Code {
    std::size_t sizeAt, begin, size;
};
std::optional<Code> findCode(std::span<const std::uint8_t> data, std::size_t at, std::size_t end) {
    const auto uniforms = read<std::uint16_t>(data, at + 8);
    if (!uniforms) return std::nullopt;
    std::size_t p = at + 10;
    for (int i = 0; i < *uniforms; ++i) {
        const auto name = read<std::uint8_t>(data, p);
        if (!name) return std::nullopt;
        p += 1 + std::size_t(*name) + 6;
    }
    const auto size = read<std::uint32_t>(data, p);
    if (!size || p + 4 + *size > end) return std::nullopt;
    return Code{p, p + 4, *size};
}
}

Replacements readReplacements(std::span<const std::uint8_t> data) {
    if (data.size() < 12 || std::memcmp(data.data(), "CHSH", 4) != 0 || *read<std::uint32_t>(data, 4) != 1) return {};
    Replacements result;
    std::size_t at = 12;
    for (std::uint32_t i = 0, count = *read<std::uint32_t>(data, 8); i < count; ++i) {
        const auto hash = read<std::uint64_t>(data, at);
        const auto size = read<std::uint32_t>(data, at + 8), length = read<std::uint32_t>(data, at + 12);
        if (!hash || !size || !length || *length > data.size() - at - 16) return {};
        const auto code = data.subspan(at + 16, *length);
        result.shaders.emplace(Replacements::Key{*hash, *size}, std::vector<std::uint8_t>(code.begin(), code.end()));
        at += 16 + *length;
    }
    return result;
}

Patched patchMaterial(std::span<const std::uint8_t> material, Replacements const& replacements) {
    Patched result;
    result.material.reserve(material.size() * 2);
    const auto copy = [&](std::size_t from, std::size_t to) {
        result.material.insert(result.material.end(), material.begin() + std::ptrdiff_t(from), material.begin() + std::ptrdiff_t(to));
    };
    std::size_t copied = 0;
    for (std::size_t at = 4; at + 12 <= material.size(); ++at) {
        if (std::memcmp(material.data() + at, "FSH\x05", 4) != 0) continue;
        // The shader is stored as a byte array: its size comes first.
        const auto whole = *read<std::uint32_t>(material, at - 4);
        if (whole > material.size() - at) continue;
        const auto code = findCode(material, at, at + whole);
        if (!code) continue;
        const auto found = replacements.shaders.find({fnv(material.subspan(code->begin, code->size)), std::uint32_t(code->size)});
        if (found != replacements.shaders.end()) {
            const auto& ours = found->second;
            copy(copied, at);
            writeSize(result.material, result.material.size() - 4, std::uint32_t(whole - code->size + ours.size()));
            copy(at, code->begin);
            writeSize(result.material, result.material.size() - 4, std::uint32_t(ours.size()));
            result.material.insert(result.material.end(), ours.begin(), ours.end());
            copied = code->begin + code->size;
            ++result.replaced;
        }
        at += whole - 1;
    }
    copy(copied, material.size());
    return result;
}
}
