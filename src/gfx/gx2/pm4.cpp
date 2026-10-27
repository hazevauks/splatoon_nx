// SPDX-License-Identifier: MIT
#include "gfx/gx2/pm4.h"

#include "common/log.h"

#include <cstring>

namespace splatnx::gx2::pm4 {

void Writer::BeginGuestList(uint8_t* host_ptr, uint32_t guest_addr, uint32_t capacity_bytes) {
    list_ptr_ = host_ptr;
    list_guest_ = guest_addr;
    list_capacity_ = capacity_bytes / 4;
    list_used_ = 0;
    overflow_warned_ = false;
}

uint32_t Writer::EndGuestList() {
    // Display lists must be padded to 32 bytes with type-2 fillers (GX2 does
    // the same so the CP can prefetch whole cache lines).
    while ((list_used_ & 7) && list_used_ < list_capacity_) Dword(0x80000000u);
    const uint32_t bytes = list_used_ * 4;
    list_ptr_ = nullptr;
    list_guest_ = 0;
    list_capacity_ = list_used_ = 0;
    return bytes;
}

void Writer::Dword(uint32_t v) {
    if (list_ptr_) {
        if (list_used_ >= list_capacity_) {
            if (!overflow_warned_) SNX_ERROR("pm4", "display list overflow at 0x%08x", list_guest_);
            overflow_warned_ = true;
            return;
        }
        store_be<uint32_t>(list_ptr_ + list_used_ * 4, v);
        ++list_used_;
    } else {
        ring_.push_back(to_be(v));
    }
}

void Writer::Packet3(Opcode op, std::initializer_list<uint32_t> body) {
    Packet3(op, std::span<const uint32_t>(body.begin(), body.size()));
}

void Writer::Packet3(Opcode op, std::span<const uint32_t> body) {
    Dword(Type3(op, uint32_t(body.size())));
    for (uint32_t v : body) Dword(v);
}

void Writer::SetRegs(Opcode op, uint32_t space_base, uint32_t first, std::span<const uint32_t> values) {
    Dword(Type3(op, uint32_t(values.size()) + 1));
    Dword(first - space_base);
    for (uint32_t v : values) Dword(v);
}

void Writer::SetContextReg(uint32_t reg, uint32_t value) {
    const uint32_t v[1] = {value};
    SetRegs(kSetContextReg, kContextBase, reg, v);
}

void Writer::SetConfigReg(uint32_t reg, uint32_t value) {
    const uint32_t v[1] = {value};
    SetRegs(kSetConfigReg, kConfigBase, reg, v);
}

void Writer::Raw(const void* be_words, uint32_t bytes) {
    const auto* p = static_cast<const uint8_t*>(be_words);
    for (uint32_t i = 0; i + 4 <= bytes; i += 4) Dword(load_be<uint32_t>(p + i));
}

std::vector<uint32_t> Writer::TakeRing() {
    std::vector<uint32_t> out;
    out.swap(ring_);
    return out;
}

} // namespace splatnx::gx2::pm4
