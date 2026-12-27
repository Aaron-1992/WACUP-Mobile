#include "chip8bit/converter.hpp"
#include "chip8bit/midi.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace {

int failures = 0;

void expect(bool condition, const std::string& label) {
    if (condition) {
        std::cout << "  ok   " << label << "\n";
    } else {
        std::cout << "  FAIL " << label << "\n";
        ++failures;
    }
}

chip8bit::Note note(double start, double duration, int pitch, int channel) {
    chip8bit::Note result;
    result.start = start;
    result.duration = duration;
    result.pitch = pitch;
    result.source_channel = channel;
    result.velocity = 100;
    return result;
}

std::vector<std::uint8_t> minimal_midi() {
    std::vector<std::uint8_t> data{
        'M','T','h','d', 0,0,0,6, 0,0, 0,1, 0,96,
        'M','T','r','k', 0,0,0,22,
        0x00, 0xff, 0x51, 0x03, 0x07, 0xa1, 0x20,
        0x00, 0xc0, 0x05,
        0x00, 0x90, 0x3c, 0x64,
        0x60, 0x80, 0x3c, 0x00,
        0x00, 0xff, 0x2f, 0x00,
    };
    return data;
}

void test_midi_reader() {
    const chip8bit::Song song = chip8bit::parse_midi(minimal_midi(), "memory.mid");
    expect(song.notes.size() == 1, "MIDI reader finds the note");
    if (song.notes.size() == 1) {
        expect(song.notes[0].pitch == 60 && song.notes[0].source_channel == 0,
               "MIDI reader retains pitch and source channel");
        expect(std::abs(song.notes[0].duration - 0.5) < 0.0001,
               "MIDI reader applies the tempo map");
        expect(song.notes[0].program == 5, "MIDI reader retains the program change");
    }
    expect(song.channel_note_counts[0] == 1, "MIDI reader counts source channels");
}

void test_selection_and_preservation() {
    chip8bit::Song song;
    song.notes = {
        note(0.0, 1.0, 76, 0),   // highest source channel: melody
        note(0.0, 1.0, 36, 1),   // lowest source channel: bass
        note(0.0, 1.0, 60, 2),   // harmony
        note(0.0, 0.1, 36, 9),   // MIDI channel 10: drums
    };

    chip8bit::Settings filtered;
    filtered.groups = {"nes"};
    filtered.midi_channels = {0};
    const chip8bit::ConversionResult selection = chip8bit::convert_song(song, filtered);
    expect(selection.ok, "selected-channel conversion succeeds");
    expect(selection.selected_notes == 1 && selection.filtered_notes == 3,
           "MIDI channel selection filters the actual notes");
    expect(selection.kept_notes == 1, "selected note reaches the output");

    chip8bit::Settings pressured;
    pressured.groups = {"dmc"};
    pressured.allow_sharing = false; // important material must still survive
    const chip8bit::ConversionResult preserved = chip8bit::convert_song(song, pressured);
    expect(preserved.ok, "pressure conversion succeeds");
    expect(preserved.kept_notes == 3, "melody, bass, and drums survive one output voice");
    expect(preserved.omitted_notes == 1, "only non-important harmony is omitted");
    expect(preserved.shared_notes == 3, "important overlaps are marked for arpeggiation");
    expect(!preserved.samples.empty(), "independent renderer produces audio");
}

void test_groups_and_wav() {
    const auto voices = chip8bit::voices_for_groups({"nes", "pce", "unknown"});
    expect(voices.size() == 10, "NES and PC Engine groups expand to ten voices");

    const std::filesystem::path path =
        std::filesystem::temp_directory_path() / "chip8bit-native-core-test.wav";
    std::error_code error;
    std::filesystem::remove(path, error);
    std::string write_error;
    expect(chip8bit::write_wav_atomic(path.string(), {0.0f, 0.5f, -0.5f}, 44100,
                                      nullptr, &write_error),
           "atomic WAV writer creates a file: " + write_error);
    expect(std::filesystem::file_size(path) == 50, "WAV header and PCM size are correct");
    expect(chip8bit::write_wav_atomic(path.string(), {0.1f}, 44100,
                                      nullptr, &write_error),
           "atomic WAV writer replaces an existing file");
    expect(std::filesystem::file_size(path) == 46, "replacement does not retain old samples");
    bool temporary_left = false;
    for (const auto& entry : std::filesystem::directory_iterator(path.parent_path())) {
        const std::string name = entry.path().filename().string();
        if (name.find("chip8bit-native-core-test.wav") != std::string::npos &&
            name.size() >= 4 && name.substr(name.size() - 4) == ".tmp") {
            temporary_left = true;
        }
    }
    expect(!temporary_left, "atomic writer leaves no temporary WAV behind");
    std::filesystem::remove(path, error);
}

} // namespace

int main() {
    test_midi_reader();
    test_selection_and_preservation();
    test_groups_and_wav();
    std::cout << (failures ? "FAIL" : "PASS") << ": " << failures << " failure(s)\n";
    return failures ? 1 : 0;
}
