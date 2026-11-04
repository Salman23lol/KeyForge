#pragma once
#include <string>
#include <vector>

namespace kf {

// Converts Keyboard Mapper's keys.json (the Rust KeyConfig) into keyforge.conf text.
//
//   json     the contents of keys.json
//   confOut  the keyforge.conf text (empty if the conversion failed)
//   notes    what the user should know, one line each; the last note is always a one-line
//            summary such as "Imported 14 remaps, 2 layers; 1 skipped"
//
// Returns false only when the JSON cannot be read at all; anything that merely cannot be
// carried over is skipped with a note. The text is parsed again with parseConfig and any
// problem found is added to the notes.
bool importKeysJson(const std::wstring& json, std::wstring& confOut, std::vector<std::wstring>& notes);

}  // namespace kf
