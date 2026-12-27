#pragma once

#include "chip8bit/model.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace chip8bit {

// Read a Standard MIDI File (formats 0, 1 and 2). The parser keeps the source
// MIDI channel on every note; that identity is later used by the selection UI.
Song read_midi_file(const std::string& path);
Song parse_midi(const std::vector<std::uint8_t>& data,
                const std::string& source_path = "");

} // namespace chip8bit
