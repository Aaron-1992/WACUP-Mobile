#pragma once

#include <array>
#include <cstddef>
#include <set>
#include <string>
#include <vector>

namespace chip8bit {

enum class Role { Melody, Bass, Drum, Harmony, Counter, Rhythm };

enum class VoiceKind { Pulse, Triangle, Noise, Saw, Wavetable, Dmc };

struct Note {
    double start = 0.0;
    double duration = 0.0;
    int pitch = 60;
    int velocity = 100;
    int source_channel = 0; // Standard MIDI channel, 0..15 (UI displays 1..16).
    int track = 0;
    int program = 0;
    std::string track_name;
    Role role = Role::Harmony;

    double end() const { return start + duration; }
    bool important() const {
        return role == Role::Melody || role == Role::Bass || role == Role::Drum;
    }
};

struct Song {
    std::vector<Note> notes;
    std::vector<std::string> track_names;
    std::array<int, 16> channel_note_counts{};
    double duration = 0.0;
    std::string source_path;
    std::string title;
    std::vector<std::string> warnings;
};

struct VoiceSpec {
    std::string id;
    std::string group;
    VoiceKind kind = VoiceKind::Pulse;
    int priority = 0;
    bool noise_capable = false;
};

struct Settings {
    // Output hardware groups. "nes" is the base four-voice APU.
    std::vector<std::string> groups{"nes"};
    // Empty means all source channels. The UI always supplies an explicit set;
    // keeping empty as "all" also makes the command-line interface convenient.
    std::set<int> midi_channels;
    int sample_rate = 44100;
    float master_gain = 0.9f;
    bool allow_sharing = true;
};

struct ArrangedNote {
    Note note;
    int voice = -1;
    bool shared = false;
};

struct ConversionResult {
    bool ok = true;
    std::string error;
    std::vector<VoiceSpec> voices;
    std::vector<ArrangedNote> notes;
    std::vector<float> samples;
    int sample_rate = 44100;

    std::size_t source_notes = 0;
    std::size_t selected_notes = 0;
    std::size_t kept_notes = 0;
    std::size_t omitted_notes = 0;
    std::size_t filtered_notes = 0;
    std::size_t shared_notes = 0;
    std::vector<std::string> warnings;
};

} // namespace chip8bit
