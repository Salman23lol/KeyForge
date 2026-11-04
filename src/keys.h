#pragma once
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace kf {

// Modifier classes used by triggers (left and right variants count as the same class).
enum : uint8_t { kModCtrl = 1, kModShift = 2, kModAlt = 4, kModWin = 8 };

// Unassigned virtual key, sent around Alt/Win releases so they don't open menus or Start.
constexpr uint16_t kMaskVk = 0xE8;

// The eight physical modifier keys, in a fixed order.
extern const uint16_t kModVks[8];

uint16_t keyFromName(const std::wstring& lowerName);  // 0 if the name is unknown
std::wstring keyName(uint16_t vk);
uint8_t modClassOf(uint16_t vk);                      // 0 if vk is not a modifier
uint8_t modClassFromName(const std::wstring& lowerName);
bool isMouseVk(uint16_t vk);
bool isExtendedVk(uint16_t vk);

// A set of virtual keys that one thread (the keyboard hook) writes and another reads, with no
// locks and no allocation on the writing side. A snapshot is not atomic across the four
// words, which is fine for showing which keys are down.
class KeyBits {
public:
    void set(uint16_t vk, bool on) {
        if (vk > 255) return;
        uint64_t bit = 1ull << (vk & 63);
        if (on) w_[vk >> 6].fetch_or(bit, std::memory_order_relaxed);
        else w_[vk >> 6].fetch_and(~bit, std::memory_order_relaxed);
    }
    bool test(uint16_t vk) const {
        return vk <= 255 && (w_[vk >> 6].load(std::memory_order_relaxed) >> (vk & 63) & 1) != 0;
    }
    // The keys in the set: modifiers first (in kModVks order), then the rest by key code.
    std::vector<uint16_t> list() const;

private:
    std::atomic<uint64_t> w_[4] = {};
};

}  // namespace kf
