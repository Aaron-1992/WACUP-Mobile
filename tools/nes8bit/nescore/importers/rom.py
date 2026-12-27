"""Rip music logs embedded in NES and Genesis program ROMs.

A raw game ROM is executable code, not a music file. Some ROMs nevertheless carry
a complete VGM, GYM or Standard MIDI music log as data. This importer finds those
logs, reads them in memory, and can write the original log back out as a ripped
sidecar. It deliberately does not pretend to understand a custom audio driver:
when no such log is present, the conversion says so instead of inventing notes.

No temporary files are made while scanning. The payload is passed to the normal
importer, so timing, note extraction and the rest of the conversion pipeline are
the same as for a standalone music log.
"""

import os
import struct
from typing import List, Optional

from ..model import Song
from . import register

EXTENSIONS = (".nes", ".nsf", ".gen", ".md", ".bin")
LABEL = "NES / Genesis ROM (embedded music logs)"

# path, entries, selected entry. Keeping the selected payload avoids reading a
# large ROM a second time just to write its ripped sidecar.
_LAST = None
_MAX_ENTRIES = 32


def _u32(data: bytes, offset: int) -> int:
    if offset < 0 or offset + 4 > len(data):
        return 0
    return struct.unpack_from("<I", data, offset)[0]


def _vgm_at(data: bytes, offset: int) -> Optional[bytes]:
    if offset + 0x40 > len(data):
        return None
    version = _u32(data, offset + 0x08)
    if not 0x00000100 <= version <= 0x00000180:
        return None
    eof = _u32(data, offset + 0x04)
    size = 4 + eof if eof else len(data) - offset
    if size < 0x40 or offset + size > len(data):
        return None
    return data[offset:offset + size]


def _gym_at(data: bytes, offset: int) -> Optional[bytes]:
    """Return one GYM log, stopping at its command-level end marker."""
    if offset + 12 > len(data) or data[offset:offset + 3] != b"GYM":
        return None
    pos = offset + 12
    while pos < len(data):
        command = data[pos]
        pos += 1
        if command == 0x00:                 # YM2612 register, value
            if pos + 2 > len(data):
                return None
            pos += 2
        elif command == 0x01:               # little-endian sample delay
            if pos + 2 > len(data):
                return None
            pos += 2
        elif command == 0x02:               # SN76489 value
            if pos + 1 > len(data):
                return None
            pos += 1
        elif command == 0x03:
            return data[offset:pos]
        else:
            return None
    return None


def _midi_at(data: bytes, offset: int) -> Optional[bytes]:
    """Return one Standard MIDI File, including all of its track chunks."""
    if offset + 14 > len(data) or data[offset:offset + 4] != b"MThd":
        return None
    header_size = struct.unpack_from(">I", data, offset + 4)[0]
    if header_size < 6:
        return None
    pos = offset + 8 + header_size
    if pos > len(data):
        return None
    tracks = 0
    while pos + 8 <= len(data) and data[pos:pos + 4] == b"MTrk":
        size = struct.unpack_from(">I", data, pos + 4)[0]
        pos += 8 + size
        if pos > len(data):
            return None
        tracks += 1
    return data[offset:pos] if tracks else None


def _parse(kind: str, payload: bytes, path: str) -> Song:
    # Imports are local so the registry can load this module without a cycle.
    if kind == "vgm":
        from . import vgm
        return vgm.read_bytes(payload, path)
    if kind == "gym":
        from . import gym
        return gym.read_bytes(payload, path)
    from . import midi
    return midi.read_bytes(payload, path)


def _entries(data: bytes, path: str) -> List[dict]:
    """Find valid embedded logs, preferring the earliest file in the ROM."""
    found = []
    occupied = []
    scanners = (
        ("vgm", b"Vgm ", _vgm_at),
        ("gym", b"GYM", _gym_at),
        ("midi", b"MThd", _midi_at),
    )
    for kind, signature, extractor in scanners:
        start = 0
        while len(found) < _MAX_ENTRIES:
            offset = data.find(signature, start)
            if offset < 0:
                break
            start = offset + 1
            if any(offset >= begin and offset < end for begin, end in occupied):
                continue
            payload = extractor(data, offset)
            if not payload:
                continue
            try:
                song = _parse(kind, payload, path)
            except Exception:
                continue
            if not song.notes or song.duration <= 0:
                continue
            number = 1 + sum(1 for item in found if item["kind"] == kind)
            name = "%s %d" % (kind.upper(), number)
            song.title = "%s — %s" % (os.path.basename(path) or "ROM", name)
            song.rom_kind = kind
            song.rom_name = name
            song.rom_offset = offset
            found.append({"kind": kind, "name": name, "payload": payload,
                          "song": song, "offset": offset})
            occupied.append((offset, offset + len(payload)))
    found.sort(key=lambda item: item["offset"])
    # Names are stable after sorting, including when several logs are present.
    counters = {}
    for item in found:
        kind = item["kind"]
        counters[kind] = counters.get(kind, 0) + 1
        item["name"] = "%s %d" % (kind.upper(), counters[kind])
        item["song"].rom_name = item["name"]
        item["song"].title = "%s — %s" % (os.path.basename(path) or "ROM",
                                           item["name"])
    return found


def _read(path: str) -> bytes:
    with open(path, "rb") as handle:
        return handle.read()


def _select(entries: List[dict], sequence: str) -> Optional[dict]:
    if not entries:
        return None
    if not sequence:
        return entries[0]
    wanted = str(sequence).strip().lower()
    for index, item in enumerate(entries, 1):
        if wanted in (str(index), item["name"].lower()):
            return item
    return None


def read(path: str) -> Song:
    return read_with(path, None)


def read_with(path: str, settings=None) -> Song:
    global _LAST
    data = _read(path)
    entries = _entries(data, path)
    sequence = getattr(settings, "sequence", "") if settings else ""
    selected = _select(entries, sequence)
    _LAST = (path, entries, selected)
    if selected is None:
        song = Song(source_format="rom", source_path=path)
        if sequence and entries:
            song.add_warning("no embedded music log named '%s' was found" % sequence)
        elif b"NESM\x1a" in data:
            song.add_warning(
                "an NSF/6502 music driver was found, but it is not a VGM/GYM/MIDI "
                "log; this log ripper cannot recover its notes")
        else:
            song.add_warning(
                "no embedded VGM/GYM/MIDI music log was found in this ROM; "
                "its audio driver is game-specific and cannot be ripped by this importer")
        return song

    song = selected["song"]
    song.source_path = path
    song.ds_song = selected["name"]
    song.ds_song_index = entries.index(selected) + 1
    song.ds_song_count = len(entries)
    song.add_warning("ripped %s from the ROM's embedded %s log" %
                     (selected["name"], selected["kind"].upper()))
    return song


def catalogue(path: str, length: bool = False):
    """List embedded logs using the same shape as the DS song browser."""
    entries = _entries(_read(path), path)
    if not entries:
        return None
    lengths = {}
    if length:
        for index, item in enumerate(entries):
            lengths[index] = (item["song"].duration, len(item["song"].notes), "")
    return {
        "name": os.path.basename(path),
        "songs": [(index, 0, item["name"]) for index, item in enumerate(entries)],
        "banks": 1,
        "waves": 0,
        "chosen": entries[0]["name"],
        "lengths": lengths,
    }


def assets(path: str, directory: str, stem: str) -> List[str]:
    """Write the original ripped log, not a lossy reconstruction of it."""
    if _LAST is None or _LAST[0] != path:
        read_with(path)
    if _LAST is None or _LAST[2] is None:
        return []
    _path, _entries, selected = _LAST
    extension = {"vgm": ".vgm", "gym": ".gym", "midi": ".mid"}[selected["kind"]]
    safe = "".join(ch if ch.isalnum() or ch in " -_()" else "_"
                   for ch in stem).strip() or "song"
    if directory:
        os.makedirs(directory, exist_ok=True)
    target = os.path.join(directory, safe + extension)
    with open(target, "wb") as handle:
        handle.write(selected["payload"])
    return [target]


register("rom", LABEL)(read)
