#include "chip8bit/midi.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>
#include <fstream>
#include <iterator>
#include <map>
#include <stdexcept>
#include <tuple>
#include <utility>

namespace chip8bit {
namespace {

std::uint16_t big16(const std::vector<std::uint8_t>& data, std::size_t at) {
    return static_cast<std::uint16_t>((data[at] << 8) | data[at + 1]);
}

std::uint32_t big32(const std::vector<std::uint8_t>& data, std::size_t at) {
    return (static_cast<std::uint32_t>(data[at]) << 24) |
           (static_cast<std::uint32_t>(data[at + 1]) << 16) |
           (static_cast<std::uint32_t>(data[at + 2]) << 8) |
           static_cast<std::uint32_t>(data[at + 3]);
}

bool read_vlq(const std::vector<std::uint8_t>& data, std::size_t& pos,
              std::uint32_t& value) {
    value = 0;
    for (int count = 0; count < 4 && pos < data.size(); ++count) {
        const std::uint8_t byte = data[pos++];
        value = (value << 7) | (byte & 0x7f);
        if (!(byte & 0x80)) return true;
    }
    return false;
}

struct Event {
    std::uint32_t tick = 0;
    std::uint8_t status = 0;
    std::vector<std::uint8_t> payload;
};

struct Track {
    std::vector<Event> events;
    std::string name;
    std::uint32_t end_tick = 0;
    bool valid = true;
};

Track parse_track(const std::vector<std::uint8_t>& data, std::size_t begin,
                  std::size_t end, int index) {
    Track track;
    track.name = "Track " + std::to_string(index + 1);
    std::size_t pos = begin;
    std::uint32_t tick = 0;
    std::uint8_t running = 0;

    while (pos < end) {
        std::uint32_t delta = 0;
        if (!read_vlq(data, pos, delta) || pos >= end) {
            track.valid = false;
            break;
        }
        tick += delta;
        track.end_tick = tick;
        if (pos >= end) break;

        std::uint8_t status = data[pos];
        if (status & 0x80) {
            ++pos;
            if (status < 0xf0) running = status;
        } else {
            status = running;
            if (!status) {
                track.valid = false;
                break;
            }
        }

        if (status == 0xff) {
            if (pos >= end) { track.valid = false; break; }
            const std::uint8_t type = data[pos++];
            std::uint32_t length = 0;
            if (!read_vlq(data, pos, length) || length > end - pos) {
                track.valid = false;
                break;
            }
            Event event;
            event.tick = tick;
            event.status = status;
            event.payload.push_back(type);
            event.payload.insert(event.payload.end(), data.begin() + pos,
                                 data.begin() + pos + length);
            track.events.push_back(std::move(event));
            if (type == 0x03 && length) {
                const std::string name(reinterpret_cast<const char*>(data.data() + pos),
                                       length);
                if (!name.empty()) track.name = name;
            }
            pos += length;
            if (type == 0x2f) break;
            continue;
        }

        if (status == 0xf0 || status == 0xf7) {
            std::uint32_t length = 0;
            if (!read_vlq(data, pos, length) || length > end - pos) {
                track.valid = false;
                break;
            }
            pos += length;
            continue;
        }

        if (status < 0x80 || status >= 0xf0) {
            track.valid = false;
            break;
        }
        const std::uint8_t kind = status & 0xf0;
        const std::size_t count = (kind == 0xc0 || kind == 0xd0) ? 1 : 2;
        if (count > end - pos) { track.valid = false; break; }
        Event event;
        event.tick = tick;
        event.status = status;
        event.payload.assign(data.begin() + pos, data.begin() + pos + count);
        track.events.push_back(std::move(event));
        pos += count;
    }
    return track;
}

class TickConverter {
public:
    TickConverter(std::uint16_t division,
                  std::vector<std::pair<std::uint32_t, std::uint32_t>> tempos)
        : division_(division), tempos_(std::move(tempos)) {
        if (tempos_.empty()) tempos_.push_back({0, 500000});
        std::stable_sort(tempos_.begin(), tempos_.end(),
                         [](const auto& a, const auto& b) { return a.first < b.first; });
    }

    double seconds(std::uint32_t tick) const {
        if (division_ & 0x8000) {
            const int fps = 256 - (division_ >> 8);
            const int ticks_per_frame = division_ & 0xff;
            if (fps <= 0 || ticks_per_frame <= 0) return 0.0;
            return static_cast<double>(tick) /
                   (static_cast<double>(fps) * ticks_per_frame);
        }
        const double ticks_per_quarter = std::max(1, static_cast<int>(division_));
        double seconds = 0.0;
        std::uint32_t last_tick = 0;
        std::uint32_t tempo = 500000;
        for (const auto& change : tempos_) {
            if (change.first > tick) break;
            if (change.first < last_tick) continue;
            seconds += static_cast<double>(change.first - last_tick) /
                       ticks_per_quarter * (tempo / 1000000.0);
            last_tick = change.first;
            tempo = change.second ? change.second : 500000;
        }
        seconds += static_cast<double>(tick - last_tick) / ticks_per_quarter *
                   (tempo / 1000000.0);
        return seconds;
    }

private:
    std::uint16_t division_;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> tempos_;
};

using NoteKey = std::tuple<int, int, int>; // track, channel, pitch
struct ActiveNote {
    std::uint32_t start_tick = 0;
    int pitch = 60;
    int velocity = 100;
    int program = 0;
};

void close_note(Song& song, const ActiveNote& active, int track, int channel,
                std::uint32_t end_tick, const TickConverter& converter,
                const std::string& track_name) {
    const double start = converter.seconds(active.start_tick);
    const double end = converter.seconds(end_tick);
    Note note;
    note.start = start;
    note.duration = std::max(0.001, end - start);
    note.pitch = active.pitch;
    note.velocity = active.velocity;
    note.source_channel = channel;
    note.track = track;
    note.program = active.program;
    note.track_name = track_name;
    const double note_end = note.end();
    song.notes.push_back(std::move(note));
    ++song.channel_note_counts[channel];
    song.duration = std::max(song.duration, note_end);
}

} // namespace

Song parse_midi(const std::vector<std::uint8_t>& data,
                const std::string& source_path) {
    Song song;
    song.source_path = source_path;
    if (data.size() < 14 || std::string(reinterpret_cast<const char*>(data.data()), 4) != "MThd") {
        song.warnings.push_back("not a Standard MIDI File: missing MThd header");
        return song;
    }
    const std::uint32_t header_length = big32(data, 4);
    if (header_length < 6 || 8ull + header_length > data.size()) {
        song.warnings.push_back("invalid MIDI header length");
        return song;
    }
    const std::uint16_t format = big16(data, 8);
    const std::uint16_t declared_tracks = big16(data, 10);
    const std::uint16_t division = big16(data, 12);
    if (format == 2) {
        song.warnings.push_back("format 2 tracks are merged into one timeline");
    }

    std::vector<Track> tracks;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> tempos{{0, 500000}};
    std::size_t pos = 8 + header_length;
    while (pos + 8 <= data.size()) {
        const std::string kind(reinterpret_cast<const char*>(data.data() + pos), 4);
        const std::uint32_t length = big32(data, pos + 4);
        pos += 8;
        if (length > data.size() - pos) {
            song.warnings.push_back("truncated MIDI chunk");
            break;
        }
        if (kind == "MTrk") {
            Track track = parse_track(data, pos, pos + length,
                                      static_cast<int>(tracks.size()));
            if (!track.valid) song.warnings.push_back("a MIDI track was malformed; readable notes were kept");
            for (const Event& event : track.events) {
                if (event.status == 0xff && event.payload.size() >= 4 &&
                    event.payload[0] == 0x51) {
                    const std::uint32_t tempo =
                        (static_cast<std::uint32_t>(event.payload[1]) << 16) |
                        (static_cast<std::uint32_t>(event.payload[2]) << 8) |
                        event.payload[3];
                    if (tempo) tempos.push_back({event.tick, tempo});
                }
            }
            tracks.push_back(std::move(track));
        }
        pos += length;
    }
    // Some writers declare one fewer track than they actually emit (a tempo
    // track is a common example). Readable tracks are still useful, so do not
    // reject or warn away the music because of that metadata mismatch.
    (void)declared_tracks;
    if (tracks.empty()) {
        song.warnings.push_back("no MIDI tracks found");
        return song;
    }

    TickConverter converter(division, tempos);
    int unterminated = 0;
    for (std::size_t track_index = 0; track_index < tracks.size(); ++track_index) {
        const Track& track = tracks[track_index];
        std::map<NoteKey, std::deque<ActiveNote>> active;
        std::array<int, 16> programs{};
        for (const Event& event : track.events) {
            if (event.status == 0xff) continue;
            const int channel = event.status & 0x0f;
            const int kind = event.status & 0xf0;
            if (kind == 0xc0 && !event.payload.empty()) {
                programs[channel] = event.payload[0];
                continue;
            }
            if (kind != 0x80 && kind != 0x90) continue;
            if (event.payload.size() < 2) continue;
            const int pitch = event.payload[0];
            const int velocity = event.payload[1];
            const NoteKey key(static_cast<int>(track_index), channel, pitch);
            if (kind == 0x90 && velocity > 0) {
                active[key].push_back(ActiveNote{event.tick, pitch, velocity,
                                                 programs[channel]});
                continue;
            }
            auto found = active.find(key);
            if (found == active.end() || found->second.empty()) continue;
            const ActiveNote note = found->second.front();
            found->second.pop_front();
            close_note(song, note, static_cast<int>(track_index), channel,
                       event.tick, converter, track.name);
        }
        for (auto& entry : active) {
            for (const ActiveNote& note : entry.second) {
                close_note(song, note, static_cast<int>(track_index),
                           std::get<1>(entry.first), track.end_tick,
                           converter, track.name);
                ++unterminated;
            }
        }
    }
    if (unterminated) {
        song.warnings.push_back(std::to_string(unterminated) +
                                " unterminated note(s) were closed at the end of their track");
    }
    if (song.notes.empty()) song.warnings.push_back("no MIDI notes found");
    std::sort(song.notes.begin(), song.notes.end(), [](const Note& a, const Note& b) {
        if (a.start != b.start) return a.start < b.start;
        return a.pitch < b.pitch;
    });
    return song;
}

Song read_midi_file(const std::string& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("cannot open MIDI file: " + path);
    const std::vector<char> bytes((std::istreambuf_iterator<char>(input)),
                                  std::istreambuf_iterator<char>());
    const std::vector<std::uint8_t> data(bytes.begin(), bytes.end());
    return parse_midi(data, path);
}

} // namespace chip8bit
