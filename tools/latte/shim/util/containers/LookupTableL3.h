// SPDX-License-Identifier: MIT
// Shim for Cemu's 3-level lookup table (the runtime fetch-shader cache,
// unused offline): a plain map with the same lookup/store interface.
#pragma once
template <int L1, int L2, int L3, typename T>
class LookupTableL3 {
public:
    T lookup(uint32 key) const {
        auto it = map_.find(key);
        return it == map_.end() ? T{} : it->second;
    }
    void store(uint32 key, T value) { map_[key] = value; }

private:
    std::unordered_map<uint32, T> map_;
};
