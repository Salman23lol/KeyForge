#pragma once
#include <cstdint>
#include <string>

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

}  // namespace kf
