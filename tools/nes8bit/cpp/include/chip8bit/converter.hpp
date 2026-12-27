#pragma once

#include "chip8bit/model.hpp"

#include <atomic>
#include <string>
#include <vector>

namespace chip8bit {

// Expand output group names into the hardware voices available to the arranger.
// Unknown groups are ignored; convert() reports the case where none remain.
std::vector<VoiceSpec> voices_for_groups(const std::vector<std::string>& groups);

// Classify, filter and arrange a song, then render independent channel stems.
// Important notes are placed before harmony and are never silently discarded.
ConversionResult convert_song(const Song& song, const Settings& settings,
                              const std::atomic<bool>* cancel = nullptr);

// Write 16-bit PCM WAV through a temporary file and rename it only after the
// complete write succeeds. Returns false if cancellation wins or an I/O error
// occurs; an existing destination is never truncated by this function.
bool write_wav_atomic(const std::string& path, const std::vector<float>& samples,
                      int sample_rate, const std::atomic<bool>* cancel = nullptr,
                      std::string* error = nullptr);

const char* role_name(Role role);
const char* voice_kind_name(VoiceKind kind);

} // namespace chip8bit
