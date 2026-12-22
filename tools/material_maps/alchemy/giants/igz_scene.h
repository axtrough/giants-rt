#pragma once

// IGZ v6 scene parser for Skylanders Giants.
// Format: "IGZ\x01" magic, big-endian, 0x800 header with section table at +0x10.
// Section 0 = fixup section. Pools = sections 1+.
// Fixup types: 0=type names, 2=external IDs, 5=object offsets (RVTB), 0xA=memory handles.

#include "giants/types.h"
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace giants {

class IgzScene {
public:
    // Reader callback: copies [offset, offset+size) to out
    using Reader = std::function<bool(uint64_t offset, size_t size, uint8_t* out)>;

    static std::unique_ptr<IgzScene> Parse(Reader reader, uint64_t length);
    // Convenience: parse from buffer
    static std::unique_ptr<IgzScene> Parse(const uint8_t* data, size_t size);

    uint32_t version() const { return version_; }
    const std::vector<std::string>& type_names() const { return types_; }

    struct Image {
        std::string name;
        uint64_t object = 0;
        int width = 0;
        int height = 0;
    };
    std::vector<Image> Images() const;

    std::vector<uint64_t> ObjectOffsets() const;
    std::vector<uint64_t> Objects(std::string_view type) const;
    std::string StringField(uint64_t object, uint32_t field) const;
    std::optional<std::vector<uint8_t>> MemoryField(uint64_t object, uint32_t size_field) const;
    uint32_t Be32(uint64_t at) const;
    uint16_t Be16(uint64_t at) const;
    uint64_t ResolvePointer(uint32_t tagged) const;
    std::optional<uint64_t> Deserialize(uint32_t value) const;
    bool ReadBytes(uint64_t at, size_t size, uint8_t* out) const;
    std::optional<std::vector<uint8_t>> MemoryHandleData(uint32_t handle_index) const;

private:
    struct Fixup {
        uint32_t count;
        uint64_t start;
        uint64_t end;
    };
    const Fixup* fixup(uint32_t type) const;
    std::string String(uint64_t at) const;

    Reader reader_;
    uint64_t length_ = 0;
    uint32_t version_ = 0;
    std::vector<uint64_t> pools_;
    uint64_t fixup_base_ = 0;
    std::vector<uint8_t> fixup_data_;
    std::unordered_map<uint32_t, Fixup> fixups_;
    std::vector<std::string> types_;
};

} // namespace giants
