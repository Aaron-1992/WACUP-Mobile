#include "cli.hpp"

#include "chip8bit/converter.hpp"
#include "chip8bit/midi.hpp"

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace chip8bit {
namespace {

void usage() {
    std::cout
        << "chip8bit native — standalone C++ MIDI converter\n\n"
        << "Usage:\n"
        << "  chip8bit_native --cli INPUT.mid --output OUTPUT.wav [options]\n"
        << "  chip8bit_native --cli INPUT.mid --list-channels\n\n"
        << "Options:\n"
        << "  --groups nes,dual,pce,vrc6,mmc5,fds,n163,psg,dmc  Output groups\n"
        << "  --midi-channels 1,2,3,10                         Source channels to keep\n"
        << "  --rate 44100                                     Sample rate\n"
        << "  --list-channels                                  List source channels and note counts\n";
}

std::vector<std::string> split(const std::string& text, char delimiter) {
    std::vector<std::string> parts;
    std::stringstream stream(text);
    std::string part;
    while (std::getline(stream, part, delimiter)) {
        const auto first = part.find_first_not_of(" \t");
        if (first == std::string::npos) continue;
        const auto last = part.find_last_not_of(" \t");
        parts.push_back(part.substr(first, last - first + 1));
    }
    return parts;
}

bool parse_channels(const std::string& text, std::set<int>& channels,
                    std::string& error) {
    channels.clear();
    for (std::string part : split(text, ',')) {
        try {
            const auto dash = part.find('-');
            if (dash != std::string::npos) {
                const int first = std::stoi(part.substr(0, dash));
                const int last = std::stoi(part.substr(dash + 1));
                if (first < 1 || last > 16 || first > last) throw std::invalid_argument("range");
                for (int channel = first; channel <= last; ++channel) channels.insert(channel - 1);
            } else {
                const int channel = std::stoi(part);
                if (channel < 1 || channel > 16) throw std::invalid_argument("channel");
                channels.insert(channel - 1);
            }
        } catch (...) {
            error = "MIDI channels must be numbers from 1 to 16 (for example 1,2,10).";
            return false;
        }
    }
    return true;
}

std::string default_output(const std::string& input) {
    const std::filesystem::path source(input);
    return (source.parent_path() / (source.stem().string() + " [native].wav")).string();
}

} // namespace

int run_cli(int argc, char** argv) {
    std::string input;
    std::string output;
    std::string group_text = "nes";
    std::string channel_text;
    bool list_channels = false;
    int rate = 44100;

    for (int index = 1; index < argc; ++index) {
        const std::string argument = argv[index];
        auto value = [&](const char* option) -> std::string {
            if (index + 1 >= argc) {
                std::cerr << option << " needs a value\n";
                return {};
            }
            return argv[++index];
        };
        if (argument == "--cli") continue;
        if (argument == "--help" || argument == "-h") { usage(); return 0; }
        if (argument == "--input" || argument == "-i") input = value("--input");
        else if (argument == "--output" || argument == "-o") output = value("--output");
        else if (argument == "--groups") group_text = value("--groups");
        else if (argument == "--midi-channels") channel_text = value("--midi-channels");
        else if (argument == "--rate") {
            try { rate = std::stoi(value("--rate")); }
            catch (...) { std::cerr << "invalid sample rate\n"; return 2; }
        } else if (argument == "--list-channels") list_channels = true;
        else if (!argument.empty() && argument[0] != '-' && input.empty()) input = argument;
        else { std::cerr << "unknown option: " << argument << "\n"; usage(); return 2; }
    }
    if (input.empty()) { usage(); return 2; }

    try {
        Song song = read_midi_file(input);
        for (const std::string& warning : song.warnings) std::cerr << "warning: " << warning << "\n";
        if (list_channels) {
            std::cout << "Source MIDI channels in " << input << ":\n";
            for (int channel = 0; channel < 16; ++channel) {
                if (song.channel_note_counts[channel]) {
                    std::cout << "  " << (channel + 1) << ": "
                              << song.channel_note_counts[channel] << " notes\n";
                }
            }
            return song.notes.empty() ? 1 : 0;
        }
        if (song.notes.empty()) {
            std::cerr << "No MIDI notes were found; nothing was converted.\n";
            return 1;
        }

        Settings settings;
        settings.groups = split(group_text, ',');
        settings.sample_rate = rate;
        if (!channel_text.empty()) {
            std::string error;
            if (!parse_channels(channel_text, settings.midi_channels, error)) {
                std::cerr << error << "\n";
                return 2;
            }
        }
        if (settings.groups.empty()) {
            std::cerr << "Select at least one output group.\n";
            return 2;
        }
        if (output.empty()) output = default_output(input);
        ConversionResult result = convert_song(song, settings);
        for (const std::string& warning : result.warnings) std::cerr << "warning: " << warning << "\n";
        if (!result.ok) {
            std::cerr << result.error << "\n";
            return 1;
        }
        std::string error;
        if (!write_wav_atomic(output, result.samples, result.sample_rate, nullptr, &error)) {
            std::cerr << error << "\n";
            return 1;
        }
        std::cout << "Converted " << result.kept_notes << " of " << result.selected_notes
                  << " selected notes (" << result.filtered_notes << " filtered, "
                  << result.omitted_notes << " omitted, " << result.shared_notes
                  << " shared) to " << output << "\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << "\n";
        return 1;
    }
}

} // namespace chip8bit
