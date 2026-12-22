#include "giants/igz_scene.h"
#include <algorithm>
#include <cstring>
#include <cstdio>

namespace giants {
namespace {

constexpr uint32_t kVersion = 6;
constexpr uint32_t kHeaderSize = 0x800;
constexpr uint32_t kMaxSections = 16;
constexpr uint32_t kFixupTypes = 0;
constexpr uint32_t kFixupExternalIds = 2;
constexpr uint32_t kFixupObjects = 5;
constexpr uint32_t kFixupHandles = 0xA;

uint32_t ReadBe32(const uint8_t* p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
}

} // namespace

std::unique_ptr<IgzScene> IgzScene::Parse(Reader reader, uint64_t length) {
    if (length < kHeaderSize) return nullptr;
    uint8_t h[kHeaderSize];
    if (!reader(0, sizeof(h), h)) return nullptr;
    if (std::memcmp(h, "IGZ\x01", 4) != 0 || ReadBe32(h + 4) != kVersion) return nullptr;

    auto scene = std::make_unique<IgzScene>();
    scene->reader_ = std::move(reader);
    scene->length_ = length;
    scene->version_ = kVersion;

    std::vector<std::pair<uint64_t, uint64_t>> sections;
    for (uint32_t i = 0; i < kMaxSections; ++i) {
        const uint8_t* s = h + 0x10 + 16 * i;
        uint32_t off = ReadBe32(s);
        if (!off) break;
        sections.emplace_back(off, ReadBe32(s + 4));
    }
    if (sections.size() < 2 || sections[0].first + sections[0].second > length ||
        sections[0].second < 0x1C || sections[0].second > 0x1000000) {
        return nullptr;
    }

    for (size_t i = 1; i < sections.size(); ++i)
        scene->pools_.push_back(sections[i].first);

    scene->fixup_base_ = sections[0].first;
    scene->fixup_data_.resize(size_t(sections[0].second));
    if (!scene->reader_(scene->fixup_base_, scene->fixup_data_.size(), scene->fixup_data_.data()))
        return nullptr;

    const auto& f = scene->fixup_data_;
    for (size_t p = ReadBe32(f.data() + 0x0C); p + 24 <= f.size();) {
        const uint8_t* r = f.data() + p;
        uint32_t type = ReadBe32(r);
        uint32_t count = ReadBe32(r + 12);
        uint32_t size = ReadBe32(r + 16);
        uint32_t start = ReadBe32(r + 20);
        if (size < 24 || p + size > f.size() || start > size) break;
        scene->fixups_[type] = Fixup{count, scene->fixup_base_ + p + start, scene->fixup_base_ + p + size};
        p += size;
    }

    if (const Fixup* types = scene->fixup(kFixupTypes)) {
        uint64_t p = types->start;
        for (uint32_t i = 0; i < types->count && p < types->end; ++i) {
            std::string name = scene->String(p);
            p += name.size() + 1;
            scene->types_.push_back(std::move(name));
        }
    }
    if (scene->types_.empty() || !scene->fixup(kFixupObjects)) return nullptr;

    fprintf(stderr, "[IGZ] v%u: %zu sections, %zu types\n",
            scene->version_, sections.size(), scene->types_.size());
    for (size_t i = 0; i < scene->types_.size() && i < 10; i++)
        fprintf(stderr, "  type[%zu]: %s\n", i, scene->types_[i].c_str());

    return scene;
}

std::unique_ptr<IgzScene> IgzScene::Parse(const uint8_t* data, size_t size) {
    return Parse([data, size](uint64_t offset, size_t len, uint8_t* out) -> bool {
        if (offset + len > size) return false;
        std::memcpy(out, data + offset, len);
        return true;
    }, size);
}

const IgzScene::Fixup* IgzScene::fixup(uint32_t type) const {
    auto it = fixups_.find(type);
    return it == fixups_.end() ? nullptr : &it->second;
}

uint32_t IgzScene::Be32(uint64_t at) const {
    uint8_t b[4];
    if (at >= fixup_base_ && at + 4 <= fixup_base_ + fixup_data_.size()) {
        std::memcpy(b, fixup_data_.data() + (at - fixup_base_), 4);
    } else if (at + 4 > length_ || !reader_(at, 4, b)) {
        return 0;
    }
    return ReadBe32(b);
}

uint16_t IgzScene::Be16(uint64_t at) const {
    uint32_t v = Be32(at & ~uint64_t(3));
    return uint16_t((at & 2) ? v : v >> 16);
}

uint64_t IgzScene::ResolvePointer(uint32_t tagged) const {
    auto r = Deserialize(tagged);
    return r ? *r : 0;
}

std::optional<uint64_t> IgzScene::Deserialize(uint32_t value) const {
    uint32_t pool = value >> 24;
    if (pool >= pools_.size()) return std::nullopt;
    return pools_[pool] + (value & 0x00FFFFFF);
}

std::string IgzScene::String(uint64_t at) const {
    std::string out;
    constexpr size_t kChunk = 64, kMax = 512;
    uint8_t chunk[kChunk];
    while (out.size() < kMax && at < length_) {
        size_t n = size_t(std::min<uint64_t>(kChunk, length_ - at));
        if (at >= fixup_base_ && at + n <= fixup_base_ + fixup_data_.size()) {
            std::memcpy(chunk, fixup_data_.data() + (at - fixup_base_), n);
        } else if (!reader_(at, n, chunk)) {
            break;
        }
        for (size_t i = 0; i < n; ++i) {
            if (!chunk[i]) return out;
            out.push_back(char(chunk[i]));
        }
        at += n;
    }
    return out;
}

std::string IgzScene::StringField(uint64_t object, uint32_t field) const {
    uint32_t ptr = Be32(object + field);
    if (!ptr) return {};
    return String(ResolvePointer(ptr));
}

std::vector<uint64_t> IgzScene::ObjectOffsets() const {
    std::vector<uint64_t> out;
    const Fixup* objects = fixup(kFixupObjects);
    if (!objects) return out;
    const uint8_t* data = fixup_data_.data() + (objects->start - fixup_base_);
    const size_t size = size_t(objects->end - objects->start);
    size_t pos = 0;
    bool high = false;
    auto nibble = [&]() -> uint32_t {
        if (pos >= size) return 0;
        uint32_t v;
        if (!high) { v = data[pos] & 0xF; }
        else { v = data[pos] >> 4; ++pos; }
        high = !high;
        return v;
    };
    uint32_t previous = 0;
    for (uint32_t i = 0; i < objects->count && pos < size; ++i) {
        uint32_t cur = nibble();
        uint32_t value = cur & 7;
        int shift = 3;
        while (cur & 8) { cur = nibble(); value |= (cur & 7) << shift; shift += 3; }
        previous += value * 4 + 4;
        if (auto at = Deserialize(previous)) out.push_back(*at);
    }
    return out;
}

std::vector<uint64_t> IgzScene::Objects(std::string_view type) const {
    std::vector<uint64_t> out;
    for (uint64_t object : ObjectOffsets()) {
        uint32_t index = Be32(object);
        if (index < types_.size() && types_[index] == type) out.push_back(object);
    }
    return out;
}

std::optional<std::vector<uint8_t>> IgzScene::MemoryField(uint64_t object, uint32_t size_field) const {
    constexpr uint32_t kMaxSize = 0x1000000;
    uint32_t sz = Be32(object + size_field) & 0x0FFFFFFF;
    auto at = Deserialize(Be32(object + size_field + 4));
    if (!at || sz > kMaxSize || *at + sz > length_) return std::nullopt;
    std::vector<uint8_t> out(sz);
    if (sz && !reader_(*at, out.size(), out.data())) return std::nullopt;
    return out;
}

bool IgzScene::ReadBytes(uint64_t at, size_t size, uint8_t* out) const {
    if (at + size > length_) return false;
    return reader_(at, size, out);
}

std::optional<std::vector<uint8_t>> IgzScene::MemoryHandleData(uint32_t handle_index) const {
    const Fixup* handles = fixup(kFixupHandles);
    if (!handles || handle_index >= handles->count) return std::nullopt;
    uint64_t entry = handles->start + 8 * uint64_t(handle_index);
    uint32_t sz = Be32(entry) & 0x0FFFFFFF;
    auto at = Deserialize(Be32(entry + 4));
    if (!at || sz == 0 || *at + sz > length_) return std::nullopt;
    std::vector<uint8_t> out(sz);
    if (!reader_(*at, out.size(), out.data())) return std::nullopt;
    return out;
}

std::vector<IgzScene::Image> IgzScene::Images() const {
    std::vector<Image> out;
    for (uint64_t obj : Objects("igImage2")) {
        Image img;
        img.object = obj;
        img.name = StringField(obj, 0x08);
        img.width = Be16(obj + 0x30);
        img.height = Be16(obj + 0x32);
        out.push_back(std::move(img));
    }
    return out;
}

} // namespace giants
