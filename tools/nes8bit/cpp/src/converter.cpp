#include "chip8bit/converter.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace chip8bit {
namespace {

constexpr double PI = 3.14159265358979323846;
constexpr double EPSILON = 1.0e-7;

bool cancelled(const std::atomic<bool>* cancel) {
    return cancel && cancel->load(std::memory_order_relaxed);
}

bool overlaps(const Note& a, const Note& b) {
    return a.start < b.end() - EPSILON && b.start < a.end() - EPSILON;
}

void add_voice(std::vector<VoiceSpec>& voices, const std::string& group,
               const std::string& id, VoiceKind kind, int priority,
               bool noise_capable = false) {
    voices.push_back(VoiceSpec{id, group, kind, priority, noise_capable});
}

bool overlap_with_voice(const Note& note, int voice,
                        const std::vector<ArrangedNote>& placed) {
    for (const ArrangedNote& other : placed) {
        if (other.voice == voice && overlaps(note, other.note)) return true;
    }
    return false;
}

bool suitable_voice(const Note& note, const VoiceSpec& voice) {
    if (note.role == Role::Drum) {
        return voice.kind == VoiceKind::Noise || voice.kind == VoiceKind::Dmc ||
               voice.noise_capable;
    }
    return voice.kind != VoiceKind::Noise && voice.kind != VoiceKind::Dmc;
}

int preference(const Note& note, const VoiceSpec& voice) {
    if (note.role == Role::Drum) {
        if (voice.kind == VoiceKind::Noise) return 0;
        if (voice.kind == VoiceKind::Dmc) return 1;
        return voice.noise_capable ? 2 : 20;
    }
    if (note.role == Role::Bass && voice.kind == VoiceKind::Triangle) return 0;
    if (note.role == Role::Melody && voice.kind == VoiceKind::Pulse) return 0;
    if (voice.kind == VoiceKind::Wavetable) return 2;
    if (voice.kind == VoiceKind::Saw) return 3;
    if (voice.kind == VoiceKind::Pulse) return 1;
    if (voice.kind == VoiceKind::Triangle) return 4;
    return 8;
}

int choose_free_voice(const Note& note, const std::vector<VoiceSpec>& voices,
                      const std::vector<ArrangedNote>& placed,
                      bool require_suitable = true) {
    int best = -1;
    int best_score = 1000000;
    for (std::size_t index = 0; index < voices.size(); ++index) {
        if (require_suitable && !suitable_voice(note, voices[index])) continue;
        if (overlap_with_voice(note, static_cast<int>(index), placed)) continue;
        const int score = preference(note, voices[index]) * 100 +
                          voices[index].priority;
        if (score < best_score) {
            best_score = score;
            best = static_cast<int>(index);
        }
    }
    return best;
}

int choose_shared_voice(const Note& note, const std::vector<VoiceSpec>& voices,
                        const std::vector<ArrangedNote>& placed) {
    int best = -1;
    double best_cost = 1.0e30;
    int best_priority = 1000000;
    for (std::size_t index = 0; index < voices.size(); ++index) {
        if (!suitable_voice(note, voices[index])) continue;
        double cost = 0.0;
        int overlapping = 0;
        for (const ArrangedNote& other : placed) {
            if (other.voice != static_cast<int>(index) ||
                !overlaps(note, other.note)) continue;
            ++overlapping;
            // Important notes already placed are not allowed to be displaced.
            // Sharing is preferable to deleting the new important note.
            cost += other.note.important() ? 100.0 : 1.0;
            cost += std::max(0.0, std::min(note.duration, other.note.duration));
        }
        if (cost < best_cost ||
            (std::abs(cost - best_cost) < EPSILON &&
             voices[index].priority < best_priority)) {
            best_cost = cost;
            best_priority = voices[index].priority;
            best = static_cast<int>(index);
        }
    }
    if (best >= 0) return best;
    // A drum-only or unusual selection can have no conventional noise voice.
    // Keep the important note rather than dropping it; the renderer will share.
    for (std::size_t index = 0; index < voices.size(); ++index) {
        if (best < 0 || voices[index].priority < best_priority) {
            best = static_cast<int>(index);
            best_priority = voices[index].priority;
        }
    }
    return best;
}

void classify_roles(std::vector<Note>& notes) {
    struct Summary {
        int channel = 0;
        int count = 0;
        double pitch = 0.0;
        double duration = 0.0;
    };
    std::map<int, Summary> summaries;
    for (const Note& note : notes) {
        Summary& summary = summaries[note.source_channel];
        summary.channel = note.source_channel;
        ++summary.count;
        summary.pitch += note.pitch;
        summary.duration += note.duration;
    }
    for (auto& entry : summaries) {
        entry.second.pitch /= entry.second.count;
        entry.second.duration /= entry.second.count;
    }

    std::vector<Summary> melodic;
    for (const auto& entry : summaries) {
        if (entry.first != 9) melodic.push_back(entry.second);
    }
    std::sort(melodic.begin(), melodic.end(), [](const Summary& a, const Summary& b) {
        return a.pitch < b.pitch;
    });
    int lowest = melodic.empty() ? -1 : melodic.front().channel;
    int highest = melodic.empty() ? -1 : melodic.back().channel;

    for (Note& note : notes) {
        if (note.source_channel == 9) {
            note.role = Role::Drum;
        } else if (summaries.size() == 1 || note.source_channel == highest) {
            note.role = Role::Melody;
        } else if (note.source_channel == lowest) {
            note.role = Role::Bass;
        } else {
            const Summary& summary = summaries[note.source_channel];
            note.role = summary.duration < 0.22 ? Role::Counter : Role::Harmony;
        }
    }
}

std::vector<Note> select_notes(const Song& song, const Settings& settings,
                               ConversionResult& result) {
    std::vector<Note> selected;
    result.source_notes = song.notes.size();
    for (const Note& note : song.notes) {
        if (!settings.midi_channels.empty() &&
            !settings.midi_channels.count(note.source_channel)) {
            ++result.filtered_notes;
            continue;
        }
        selected.push_back(note);
    }
    result.selected_notes = selected.size();
    return selected;
}

std::vector<ArrangedNote> arrange_notes(std::vector<Note> notes,
                                        const std::vector<VoiceSpec>& voices,
                                        ConversionResult& result,
                                        const std::atomic<bool>* cancel) {
    classify_roles(notes);
    std::vector<Note> important;
    std::vector<Note> other;
    for (Note& note : notes) {
        (note.important() ? important : other).push_back(note);
    }
    auto by_time = [](const Note& a, const Note& b) {
        if (a.start != b.start) return a.start < b.start;
        if (a.role != b.role) return a.role == Role::Drum;
        return a.velocity > b.velocity;
    };
    std::sort(important.begin(), important.end(), by_time);
    std::sort(other.begin(), other.end(), by_time);

    std::vector<ArrangedNote> placed;
    auto place = [&](const Note& note, bool important_note) {
        if (cancelled(cancel)) return;
        int voice = choose_free_voice(note, voices, placed);
        if (voice < 0 && important_note) {
            // Important material is never silently dropped. If every suitable
            // voice is busy, retain it through the renderer's arpeggiation.
            voice = choose_shared_voice(note, voices, placed);
        }
        if (voice < 0) {
            if (!important_note) ++result.omitted_notes;
            return;
        }
        placed.push_back(ArrangedNote{note, voice, false});
    };

    for (const Note& note : important) place(note, true);
    for (const Note& note : other) place(note, false);

    // Mark actual overlaps after allocation. The renderer turns these into a
    // deterministic arpeggio rather than allowing one channel to swallow another.
    for (std::size_t i = 0; i < placed.size(); ++i) {
        for (std::size_t j = i + 1; j < placed.size(); ++j) {
            if (placed[i].voice == placed[j].voice &&
                overlaps(placed[i].note, placed[j].note)) {
                placed[i].shared = true;
                placed[j].shared = true;
            }
        }
    }
    result.shared_notes = static_cast<std::size_t>(std::count_if(
        placed.begin(), placed.end(), [](const ArrangedNote& note) { return note.shared; }));
    result.kept_notes = placed.size();
    std::sort(placed.begin(), placed.end(), [](const ArrangedNote& a,
                                               const ArrangedNote& b) {
        if (a.note.start != b.note.start) return a.note.start < b.note.start;
        return a.voice < b.voice;
    });
    return placed;
}

double frequency(int pitch) {
    return 440.0 * std::pow(2.0, (pitch - 69) / 12.0);
}

float waveform(VoiceKind kind, double phase, int pitch, int program,
               std::uint32_t& noise_state) {
    phase -= std::floor(phase);
    switch (kind) {
    case VoiceKind::Pulse: {
        const double duty = (program % 3 == 0) ? 0.125 :
                            (program % 3 == 1 ? 0.25 : 0.5);
        return phase < duty ? 1.0f : -1.0f;
    }
    case VoiceKind::Triangle:
        return static_cast<float>(1.0 - 4.0 * std::abs(phase - 0.5));
    case VoiceKind::Saw:
        return static_cast<float>(2.0 * phase - 1.0);
    case VoiceKind::Wavetable: {
        const double value = std::sin(2.0 * PI * phase) +
                             0.22 * std::sin(4.0 * PI * phase);
        return static_cast<float>(value / 1.22);
    }
    case VoiceKind::Noise:
    case VoiceKind::Dmc: {
        // A deterministic LFSR-like source keeps renders repeatable without an
        // audio library or a global random-number dependency.
        noise_state ^= noise_state << 13;
        noise_state ^= noise_state >> 17;
        noise_state ^= noise_state << 5;
        const float value = (noise_state & 0x100) ? 1.0f : -1.0f;
        (void)pitch;
        return value;
    }
    }
    return 0.0f;
}

float kind_gain(VoiceKind kind) {
    // These are fixed hardware/timbre gains, not role-based ducking. Every
    // channel keeps its own level when the stems are summed.
    switch (kind) {
    case VoiceKind::Pulse: return 0.20f;
    case VoiceKind::Triangle: return 0.24f;
    case VoiceKind::Noise: return 0.10f;
    case VoiceKind::Saw: return 0.17f;
    case VoiceKind::Wavetable: return 0.18f;
    case VoiceKind::Dmc: return 0.12f;
    }
    return 0.18f;
}

bool render_independent(const std::vector<ArrangedNote>& notes,
                        const std::vector<VoiceSpec>& voices, int sample_rate,
                        float master_gain, const std::atomic<bool>* cancel,
                        ConversionResult& result) {
    double duration = 0.25;
    for (const ArrangedNote& arranged : notes) {
        duration = std::max(duration, arranged.note.end() + 0.08);
    }
    const std::size_t frames = static_cast<std::size_t>(
        std::ceil(duration * sample_rate)) + 1;
    result.samples.assign(frames, 0.0f);
    result.sample_rate = sample_rate;

    for (std::size_t voice_index = 0; voice_index < voices.size(); ++voice_index) {
        if (cancelled(cancel)) return false;
        std::vector<const ArrangedNote*> voice_notes;
        std::vector<double> boundaries{0.0, duration};
        for (const ArrangedNote& arranged : notes) {
            if (arranged.voice != static_cast<int>(voice_index)) continue;
            voice_notes.push_back(&arranged);
            boundaries.push_back(arranged.note.start);
            boundaries.push_back(arranged.note.end());
        }
        if (voice_notes.empty()) continue;
        std::sort(voice_notes.begin(), voice_notes.end(),
                  [](const ArrangedNote* a, const ArrangedNote* b) {
                      if (a->note.start != b->note.start) return a->note.start < b->note.start;
                      return a->note.pitch < b->note.pitch;
                  });
        std::sort(boundaries.begin(), boundaries.end());
        boundaries.erase(std::unique(boundaries.begin(), boundaries.end(),
                                     [](double a, double b) {
                                         return std::abs(a - b) < EPSILON;
                                     }), boundaries.end());

        double phase = 0.0;
        std::uint32_t noise_state = 0x6d2b79f5u +
                                    static_cast<std::uint32_t>(voice_index + 1);
        for (std::size_t segment = 0; segment + 1 < boundaries.size(); ++segment) {
            const double begin = boundaries[segment];
            const double end = boundaries[segment + 1];
            if (end <= begin + EPSILON) continue;
            std::vector<const ArrangedNote*> active;
            for (const ArrangedNote* arranged : voice_notes) {
                if (arranged->note.start <= begin + EPSILON &&
                    arranged->note.end() >= end - EPSILON) active.push_back(arranged);
            }
            if (active.empty()) continue;
            const std::size_t first_frame = static_cast<std::size_t>(begin * sample_rate);
            const std::size_t last_frame = std::min(frames, static_cast<std::size_t>(
                std::ceil(end * sample_rate)));
            for (std::size_t frame = first_frame; frame < last_frame; ++frame) {
                if ((frame & 4095) == 0 && cancelled(cancel)) return false;
                const double time = static_cast<double>(frame) / sample_rate;
                std::size_t active_index = 0;
                if (active.size() > 1) {
                    active_index = static_cast<std::size_t>(
                        std::max(0.0, std::floor((time - begin) * 60.0))) % active.size();
                }
                const Note& note = active[active_index]->note;
                const double hz = std::min(frequency(note.pitch),
                                           sample_rate * 0.45);
                phase += hz / sample_rate;
                phase -= std::floor(phase);
                const double elapsed = std::max(0.0, time - note.start);
                const double remaining = std::max(0.0, note.end() - time);
                const double attack = std::min(0.008, note.duration * 0.2);
                const double release = std::min(0.020, note.duration * 0.3);
                double envelope = 1.0;
                if (attack > 0.0) envelope = std::min(envelope, elapsed / attack);
                if (release > 0.0) envelope = std::min(envelope, remaining / release);
                envelope = std::max(0.0, std::min(1.0, envelope));
                const double velocity = 0.25 + 0.75 * note.velocity / 127.0;
                const float value = waveform(voices[voice_index].kind, phase,
                                             note.pitch, note.program, noise_state);
                result.samples[frame] += static_cast<float>(
                    value * envelope * velocity * kind_gain(voices[voice_index].kind));
            }
        }
    }

    float peak = 0.0f;
    for (float sample : result.samples) peak = std::max(peak, std::abs(sample));
    const float requested_gain = std::max(0.0f, master_gain);
    float scale = requested_gain;
    // Only a uniform peak safeguard is applied. There is no per-role equalizer,
    // compressor, or ducking stage to make one channel mute another.
    if (peak * scale > 0.98f && peak > 0.0f) scale *= 0.98f / (peak * scale);
    for (float& sample : result.samples) sample *= scale;
    return !cancelled(cancel);
}

void little16(std::ostream& output, std::uint16_t value) {
    const char bytes[2] = {static_cast<char>(value & 0xff),
                           static_cast<char>((value >> 8) & 0xff)};
    output.write(bytes, 2);
}

void little32(std::ostream& output, std::uint32_t value) {
    const char bytes[4] = {static_cast<char>(value & 0xff),
                           static_cast<char>((value >> 8) & 0xff),
                           static_cast<char>((value >> 16) & 0xff),
                           static_cast<char>((value >> 24) & 0xff)};
    output.write(bytes, 4);
}

std::filesystem::path temporary_path(const std::filesystem::path& destination) {
    static std::atomic<unsigned long long> sequence{0};
    const auto stamp = std::chrono::high_resolution_clock::now().time_since_epoch().count();
    const std::string name = destination.filename().string();
    return destination.parent_path() /
           ("." + name + "." + std::to_string(stamp) + "." +
            std::to_string(++sequence) + ".tmp");
}

} // namespace

std::vector<VoiceSpec> voices_for_groups(const std::vector<std::string>& groups) {
    std::vector<VoiceSpec> voices;
    std::set<std::string> seen(groups.begin(), groups.end());
    if (seen.count("nes")) {
        add_voice(voices, "nes", "pulse1", VoiceKind::Pulse, 0);
        add_voice(voices, "nes", "pulse2", VoiceKind::Pulse, 10);
        add_voice(voices, "nes", "triangle", VoiceKind::Triangle, 20);
        add_voice(voices, "nes", "noise", VoiceKind::Noise, 5, true);
    }
    if (seen.count("dual")) {
        add_voice(voices, "dual", "nes2_pulse1", VoiceKind::Pulse, 22);
        add_voice(voices, "dual", "nes2_pulse2", VoiceKind::Pulse, 32);
        add_voice(voices, "dual", "nes2_triangle", VoiceKind::Triangle, 42);
        add_voice(voices, "dual", "nes2_noise", VoiceKind::Noise, 9, true);
    }
    if (seen.count("pce")) {
        for (int i = 0; i < 6; ++i) {
            add_voice(voices, "pce", "pce" + std::to_string(i + 1),
                      VoiceKind::Wavetable, 19 + i * 9, i >= 4);
        }
    }
    if (seen.count("vrc6")) {
        add_voice(voices, "vrc6", "vrc6_pulse1", VoiceKind::Pulse, 30);
        add_voice(voices, "vrc6", "vrc6_pulse2", VoiceKind::Pulse, 40);
        add_voice(voices, "vrc6", "vrc6_saw", VoiceKind::Saw, 25);
    }
    if (seen.count("mmc5")) {
        add_voice(voices, "mmc5", "mmc5_pulse1", VoiceKind::Pulse, 35);
        add_voice(voices, "mmc5", "mmc5_pulse2", VoiceKind::Pulse, 45);
    }
    if (seen.count("fds")) add_voice(voices, "fds", "fds", VoiceKind::Wavetable, 28);
    if (seen.count("n163")) {
        for (int i = 0; i < 8; ++i) {
            add_voice(voices, "n163", "n163_" + std::to_string(i + 1),
                      VoiceKind::Wavetable, 50 + i);
        }
    }
    if (seen.count("psg")) {
        for (int i = 0; i < 3; ++i) {
            add_voice(voices, "psg", "psg" + std::to_string(i + 1),
                      VoiceKind::Pulse, 60 + i * 2);
        }
    }
    if (seen.count("dmc")) add_voice(voices, "dmc", "dmc", VoiceKind::Dmc, 70, true);
    std::stable_sort(voices.begin(), voices.end(), [](const VoiceSpec& a,
                                                      const VoiceSpec& b) {
        return a.priority < b.priority;
    });
    return voices;
}

const char* role_name(Role role) {
    switch (role) {
    case Role::Melody: return "melody";
    case Role::Bass: return "bass";
    case Role::Drum: return "drum";
    case Role::Harmony: return "harmony";
    case Role::Counter: return "counter";
    case Role::Rhythm: return "rhythm";
    }
    return "harmony";
}

const char* voice_kind_name(VoiceKind kind) {
    switch (kind) {
    case VoiceKind::Pulse: return "pulse";
    case VoiceKind::Triangle: return "triangle";
    case VoiceKind::Noise: return "noise";
    case VoiceKind::Saw: return "saw";
    case VoiceKind::Wavetable: return "wavetable";
    case VoiceKind::Dmc: return "dmc";
    }
    return "pulse";
}

ConversionResult convert_song(const Song& song, const Settings& settings,
                              const std::atomic<bool>* cancel) {
    ConversionResult result;
    result.sample_rate = std::max(8000, std::min(192000, settings.sample_rate));
    result.voices = voices_for_groups(settings.groups);
    if (result.voices.empty()) {
        result.ok = false;
        result.error = "Select at least one output chip or console group.";
        return result;
    }
    if (cancelled(cancel)) {
        result.ok = false;
        result.error = "Conversion cancelled.";
        return result;
    }
    std::vector<Note> selected = select_notes(song, settings, result);
    if (selected.empty()) {
        result.ok = false;
        result.error = "No notes remain after the MIDI channel selection.";
        return result;
    }
    result.notes = arrange_notes(std::move(selected), result.voices, result, cancel);
    if (cancelled(cancel)) {
        result.ok = false;
        result.error = "Conversion cancelled.";
        result.samples.clear();
        return result;
    }
    if (result.notes.empty()) {
        result.ok = false;
        result.error = "No notes could be placed on the selected output channels.";
        return result;
    }
    if (result.omitted_notes) {
        result.warnings.push_back(std::to_string(result.omitted_notes) +
            " non-important note(s) were omitted because every selected channel was busy");
    }
    if (result.shared_notes) {
        result.warnings.push_back(std::to_string(result.shared_notes) +
            " important note(s) share a channel and are arpeggiated to preserve them");
    }
    if (result.filtered_notes) {
        result.warnings.push_back(std::to_string(result.filtered_notes) +
            " note(s) were excluded by the MIDI channel selection");
    }
    if (!render_independent(result.notes, result.voices, result.sample_rate,
                            settings.master_gain, cancel, result)) {
        result.ok = false;
        result.error = "Conversion cancelled.";
        result.samples.clear();
    }
    return result;
}

bool write_wav_atomic(const std::string& path, const std::vector<float>& samples,
                      int sample_rate, const std::atomic<bool>* cancel,
                      std::string* error) {
    namespace fs = std::filesystem;
    auto fail = [&](const std::string& message) {
        if (error) *error = message;
        return false;
    };
    if (cancelled(cancel)) return fail("Conversion cancelled.");
    if (sample_rate <= 0 || samples.size() > 0xffffffffu / 2u) {
        return fail("Invalid WAV size or sample rate.");
    }
    const fs::path destination(path);
    std::error_code filesystem_error;
    if (!destination.parent_path().empty()) {
        fs::create_directories(destination.parent_path(), filesystem_error);
        if (filesystem_error) return fail("Cannot create output folder: " + filesystem_error.message());
    }
    const fs::path temporary = temporary_path(destination);
    std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
    if (!output) return fail("Cannot create temporary WAV file.");
    bool installed = false;
    auto cleanup = [&]() {
        output.close();
        if (!installed) {
            std::error_code ignored;
            fs::remove(temporary, ignored);
        }
    };

    const std::uint32_t data_size = static_cast<std::uint32_t>(samples.size() * 2);
    output.write("RIFF", 4);
    little32(output, 36 + data_size);
    output.write("WAVEfmt ", 8);
    little32(output, 16);
    little16(output, 1);
    little16(output, 1);
    little32(output, static_cast<std::uint32_t>(sample_rate));
    little32(output, static_cast<std::uint32_t>(sample_rate * 2));
    little16(output, 2);
    little16(output, 16);
    output.write("data", 4);
    little32(output, data_size);

    std::array<char, 8192> buffer{};
    std::size_t used = 0;
    for (float sample : samples) {
        if (cancelled(cancel)) {
            cleanup();
            return fail("Conversion cancelled.");
        }
        const float clipped = std::max(-1.0f, std::min(1.0f, sample));
        const std::int16_t value = static_cast<std::int16_t>(
            std::lround(clipped * 32767.0f));
        buffer[used++] = static_cast<char>(value & 0xff);
        buffer[used++] = static_cast<char>((value >> 8) & 0xff);
        if (used == buffer.size()) {
            output.write(buffer.data(), static_cast<std::streamsize>(used));
            used = 0;
            if (!output) { cleanup(); return fail("Could not write WAV data."); }
        }
    }
    if (used) output.write(buffer.data(), static_cast<std::streamsize>(used));
    output.flush();
    if (!output) { cleanup(); return fail("Could not finish WAV data."); }
    output.close();
    if (cancelled(cancel)) {
        cleanup();
        return fail("Conversion cancelled.");
    }

#ifdef _WIN32
    if (!MoveFileExW(temporary.wstring().c_str(), destination.wstring().c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        cleanup();
        return fail("Could not replace the destination WAV; the original was kept.");
    }
#else
    fs::rename(temporary, destination, filesystem_error);
    if (filesystem_error) {
        cleanup();
        return fail("Could not replace the destination WAV; the original was kept: " +
                    filesystem_error.message());
    }
#endif
    installed = true;
    return true;
}

} // namespace chip8bit
