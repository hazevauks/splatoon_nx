// SPDX-License-Identifier: MIT
#include "assets/sarc.h"

#include "common/bswap.h"

#include <algorithm>
#include <cstring>

namespace splatnx::assets {

namespace {

struct Reader {
    std::span<const uint8_t> buf;
    bool big;

    template <typename T>
    std::optional<T> at(size_t off) const {
        if (off + sizeof(T) > buf.size()) return std::nullopt;
        return big ? load_be<T>(buf.data() + off) : load_le<T>(buf.data() + off);
    }
};

} // namespace

uint32_t Sarc::HashName(std::string_view name, uint32_t key) {
    uint32_t h = 0;
    for (char c : name) h = h * key + static_cast<uint32_t>(static_cast<int8_t>(c));
    return h;
}

std::optional<Sarc> Sarc::Parse(std::vector<uint8_t> data) {
    if (data.size() < 0x20 || std::memcmp(data.data(), "SARC", 4) != 0) return std::nullopt;

    // The BOM is written in the archive's own byte order: FE FF => big-endian.
    const bool big = data[6] == 0xFE && data[7] == 0xFF;
    Reader r{data, big};

    const auto hdr_size = r.at<uint16_t>(4);
    const auto data_offset = r.at<uint32_t>(0x0C);
    if (!hdr_size || !data_offset || *data_offset > data.size()) return std::nullopt;

    size_t sfat = *hdr_size;
    if (sfat + 0x0C > data.size() || std::memcmp(data.data() + sfat, "SFAT", 4) != 0) return std::nullopt;
    const auto sfat_hdr = r.at<uint16_t>(sfat + 4);
    const auto node_count = r.at<uint16_t>(sfat + 6);
    const auto hash_key = r.at<uint32_t>(sfat + 8);
    if (!sfat_hdr || !node_count || !hash_key) return std::nullopt;

    const size_t nodes = sfat + *sfat_hdr;
    const size_t sfnt = nodes + size_t(*node_count) * 0x10;
    if (sfnt + 8 > data.size() || std::memcmp(data.data() + sfnt, "SFNT", 4) != 0) return std::nullopt;
    const auto sfnt_hdr = r.at<uint16_t>(sfnt + 4);
    if (!sfnt_hdr) return std::nullopt;
    const size_t names = sfnt + *sfnt_hdr;

    Sarc sarc;
    sarc.big_endian_ = big;
    sarc.hash_key_ = *hash_key;
    sarc.entries_.reserve(*node_count);

    for (uint32_t i = 0; i < *node_count; ++i) {
        const size_t n = nodes + size_t(i) * 0x10;
        Entry e;
        e.name_hash = *r.at<uint32_t>(n + 0);
        const uint32_t attrs = *r.at<uint32_t>(n + 4);
        const uint32_t begin = *r.at<uint32_t>(n + 8);
        const uint32_t end = *r.at<uint32_t>(n + 12);
        if (end < begin || size_t(*data_offset) + end > data.size()) return std::nullopt;
        e.data_begin = *data_offset + begin;
        e.data_end = *data_offset + end;

        if ((attrs >> 24) == 1) {
            const size_t name_off = names + size_t(attrs & 0xFFFF) * 4;
            if (name_off >= data.size()) return std::nullopt;
            const auto* s = reinterpret_cast<const char*>(data.data() + name_off);
            const size_t max_len = std::min<size_t>(data.size() - name_off, *data_offset - std::min<size_t>(name_off, *data_offset));
            e.name.assign(s, strnlen(s, max_len));
        }
        sarc.entries_.push_back(std::move(e));
    }

    sarc.buffer_ = std::move(data);
    return sarc;
}

const Sarc::Entry* Sarc::Find(std::string_view name) const {
    const uint32_t hash = HashName(name, hash_key_);
    auto it = std::lower_bound(entries_.begin(), entries_.end(), hash,
                               [](const Entry& e, uint32_t h) { return e.name_hash < h; });
    // Hash collisions are legal; resolve by comparing names.
    for (; it != entries_.end() && it->name_hash == hash; ++it) {
        if (it->name.empty() || it->name == name) return &*it;
    }
    return nullptr;
}

std::span<const uint8_t> Sarc::Data(const Entry& e) const {
    return std::span<const uint8_t>(buffer_).subspan(e.data_begin, e.data_end - e.data_begin);
}

std::optional<std::span<const uint8_t>> Sarc::Read(std::string_view name) const {
    const Entry* e = Find(name);
    if (!e) return std::nullopt;
    return Data(*e);
}

} // namespace splatnx::assets
