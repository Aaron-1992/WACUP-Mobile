"""The conversion pipeline itself, shared by the window and the command line.

Keeping it in one place means the GUI and the CLI can never drift apart, and the
self tests cover the same code the user actually runs.
"""

import os
import tempfile
from dataclasses import dataclass, field
from typing import Dict, List, Optional

from . import analyze, chips, importers, mix, sampled, samples
from .arrange import Options, Stats, arrange
from . import render as render_module
from .render import RenderOptions, render, wav_bytes
from .vgmout import write_vgm


@dataclass
class Settings:
    """Everything the window lets you change, in one small object."""

    extensions: List[str] = field(default_factory=list)
    base: bool = True              # the first NES APU; can be switched off
    bits: int = 16
    rate: int = 44100
    arp_frames: int = 2
    sharing: bool = False          # arpeggio cramming is off: it sounds like mud
    dedupe: bool = True
    sampled_drums: bool = True
    stereo: bool = False
    export_vgm: bool = False
    gain: float = 0.9
    equalise: bool = True          # balance the voices against each other
    echo: bool = False             # the NES "second pulse" delay, opt-in
    limit: bool = True             # peak limiting instead of turning everything down
    compress: bool = True          # gentle master compression
    sequence: str = ""              # which song inside a bank archive (DS ROMs)
    bank: str = ""                  # which instrument bank to take with it
    samples: bool = False           # play the game's own instruments, not a chip
    builtin_drums: bool = False     # ignore the bank's own kit, use the synth one

    def chips(self):
        """The extension chips that are switched on, in display order."""
        chosen = [name for name in self.extensions if name in chips.EXTENSION_CHANNELS]
        return [name for name in chips.ordered_extensions() if name in chosen]

    def channels(self):
        return chips.build_channel_set(self.chips(), base=self.base)

    def tag(self) -> str:
        """What the file name says the music was played on."""
        if self.samples:
            return "ds"
        names = (["nes"] if self.base else []) + self.chips()
        return "+".join(names) or "silent"

    def sample_options(self) -> sampled.SampleOptions:
        """The sampled renderer's settings, from the same boxes as the chips."""
        return sampled.SampleOptions(
            rate=min(sampled.NATIVE_RATE, max(8000, int(self.rate))),
            gain=float(self.gain),
            stereo=bool(self.stereo),
            echo=bool(self.echo),
            limit=bool(self.limit),
            compress=bool(self.compress),
        )

    def arrange_options(self) -> Options:
        return Options(
            allow_sharing=self.sharing,
            dedupe=self.dedupe,
            arp_frames=max(1, int(self.arp_frames)),
        )

    def render_options(self) -> RenderOptions:
        return RenderOptions(
            rate=int(self.rate),
            bits=16 if int(self.bits) > 8 else 8,
            stereo=self.stereo,
            gain=float(self.gain),
            sampled_drums=self.sampled_drums,
            equalise=self.equalise,
            echo=self.echo,
            limit=self.limit,
            compress=self.compress,
        )


@dataclass
class Result:
    ok: bool = True
    error: str = ""
    wav_path: str = ""
    wav_bytes: bytes = b""
    vgm_path: str = ""
    name: str = ""
    seconds: float = 0.0
    voices: int = 0
    channels: Dict[str, int] = field(default_factory=dict)
    tracks: List[str] = field(default_factory=list)   # sampled mode: the archive's tracks
    stats: Optional[Stats] = None
    analysis: Optional[object] = None
    analysis_lines: List[str] = field(default_factory=list)
    notes: List = field(default_factory=list)      # arranged notes, for the pattern view
    tempo: float = 120.0
    kept: int = 0
    left_out: int = 0              # no free channel: report, never cram in
    thinned: int = 0               # extra duplicate lines dropped on purpose
    dropped: int = 0               # too short / too quiet to keep
    warnings: List[str] = field(default_factory=list)
    source_format: str = ""
    source_notes: int = 0
    render_seconds: float = 0.0
    stems: Dict[str, list] = field(default_factory=dict)   # per-channel audio, for checks
    assets: List[str] = field(default_factory=list)        # MIDI/SoundFont written next to it
    song: str = ""                                         # the song taken from an archive
    song_index: int = 0                                    # 1-based, for "12 of 37"
    song_count: int = 0
    waves: Dict[str, int] = field(default_factory=dict)    # PC Engine wave RAM
    advice: List[str] = field(default_factory=list)        # why it may sound odd
    samples_mode: bool = False      # rendered on the game's samples, not a chip
    drum_source: str = ""           # which kit the drums came from
    cancelled: bool = False         # stopped by the window; no more files follow


def _write_atomic(path: str, data: bytes, cancel_event=None) -> bool:
    """Write a complete output without truncating an existing file.

    The destination is replaced only after the temporary file has been written
    and closed. If STOP/close wins while the write is in progress, the temporary
    file is removed and the old destination is left untouched. Returns False when
    cancellation prevented the replacement.
    """
    if cancel_event is not None and cancel_event.is_set():
        return False
    directory = os.path.dirname(os.path.abspath(path))
    os.makedirs(directory, exist_ok=True)
    descriptor, temporary = tempfile.mkstemp(
        prefix=".chip8bit-", suffix=".tmp", dir=directory)
    installed = False
    try:
        with os.fdopen(descriptor, "wb") as handle:
            handle.write(data)
            handle.flush()
        if cancel_event is not None and cancel_event.is_set():
            return False
        os.replace(temporary, path)
        installed = True
        return True
    finally:
        if not installed:
            try:
                os.unlink(temporary)
            except OSError:
                pass


def output_name(source: str, settings: Settings, label: str = "") -> str:
    """The name of the .wav: the file, the song inside it (if it has names for
    them) and the chips that were on."""
    stem = os.path.splitext(os.path.basename(source))[0]
    if label:
        stem = "%s %s" % (stem, _plain_name(label))
    return "%s [%s].wav" % (stem, settings.tag())


def _plain_name(text: str) -> str:
    """Keep a song name usable as a file name (no slashes, colons, brackets...).

    A song name comes out of the archive, so it may hold anything at all: dots
    that would read as "go up a folder", NULs, or a name that is only spaces.
    """
    cleaned = "".join(ch if ch.isalnum() or ch in " -_." else "_" for ch in text)
    while ".." in cleaned:
        cleaned = cleaned.replace("..", "_")
    while "__" in cleaned:
        cleaned = cleaned.replace("__", "_")
    cleaned = cleaned.strip(" ._-")
    return " ".join(cleaned.split()) or "song"


def convert_file(source: str, settings: Settings,
                 output_path: Optional[str] = None,
                 keep_in_memory: bool = False,
                 progress=None,
                 output_dir: Optional[str] = None,
                 cancel_event=None) -> Result:
    """Import, arrange, render, and write the result. Never raises for bad input.

    ``progress`` is called as progress(stage, fraction) so a window can show what
    is happening during a long song.
    """
    import time

    def report(stage: str, fraction: float) -> None:
        if progress is not None:
            try:
                progress(stage, fraction)
            except Exception:
                pass

    started = time.time()
    result = Result(name=os.path.basename(source))

    def cancelled():
        return cancel_event is not None and cancel_event.is_set()

    def stopped():
        result.ok = False
        result.cancelled = True
        result.error = "Conversion stopped"
        return result

    if cancelled():
        return stopped()
    report("Reading", 0.05)

    try:
        song = importers.read_source(source, settings)
    except Exception as error:
        result.ok = False
        result.error = "%s: %s" % (type(error).__name__, error)
        return result
    if cancelled():
        return stopped()

    result.warnings = list(song.warnings)
    result.song = getattr(song, "ds_song", "")
    result.song_index = int(getattr(song, "ds_song_index", 0) or 0)
    result.song_count = int(getattr(song, "ds_song_count", 0) or 0)

    # One ROM can hold a hundred songs, so the song belongs in the file name:
    # converting two of them must not leave one .wav on top of the other.
    label = result.song if result.song_count > 1 else ""
    target = output_path or os.path.join(
        output_dir or os.path.dirname(os.path.abspath(source)),
        output_name(source, settings, label))
    directory = os.path.dirname(target)
    stem = os.path.splitext(os.path.basename(source))[0]
    if label:
        stem = "%s %s" % (stem, _plain_name(label))

    result.source_format = song.source_format
    result.source_notes = len(song.notes)
    if not song.notes:
        result.ok = False
        result.error = "; ".join(song.warnings) or "no notes found in this file"
        return result
    if cancelled():
        return stopped()

    report("Reading the music", 0.15)
    analysis = analyze.analyse(song)
    result.analysis = analysis
    result.analysis_lines = analysis.summary_lines()

    if settings.samples:
        return _convert_samples(source, song, analysis, settings, result, target,
                                keep_in_memory, report, started, directory, stem,
                                cancel_event)

    report("Arranging for the chip", 0.3)
    channels = settings.channels()
    if not channels:
        result.ok = False
        result.error = ("no chip is switched on — a console has to be on to "
                        "play the music")
        return result
    if cancelled():
        return stopped()
    notes, stats = arrange(song, channels, settings.arrange_options(),
                           analysis=analysis)
    if cancelled():
        return stopped()
    if not notes:
        result.ok = False
        result.error = "nothing survived arrangement (is the file empty?)"
        return result

    grouped: Dict[str, List] = {}
    for note in notes:
        grouped.setdefault(note.channel, []).append(note)

    report("Choosing the drums", 0.4)
    render_options = settings.render_options()
    render_options.cancel_event = cancel_event
    render_options.drum_kit, result.drum_source = drum_kit(
        source, notes, sampled_drums=settings.sampled_drums,
        builtin_drums=settings.builtin_drums)

    if cancelled():
        return stopped()
    report("Rendering %d notes" % len(notes), 0.45)
    try:
        pcm, stems, duration = render(notes, channels, render_options, grouped)
    except render_module.Cancelled:
        return stopped()
    if cancelled():
        return stopped()
    result.stems = stems
    report("Writing the WAV", 0.9)
    audio = wav_bytes(pcm, render_options)
    if cancelled():
        return stopped()

    if directory:
        os.makedirs(directory, exist_ok=True)

    if keep_in_memory:
        result.wav_bytes = audio
    else:
        try:
            if not _write_atomic(target, audio, cancel_event):
                return stopped()
        except OSError as error:
            result.ok = False
            result.error = "could not write %s (%s)" % (target, error)
            return result
    result.wav_path = target

    if cancelled():
        # The current WAV is complete. Do not turn closing the window into a
        # second wave of VGM/MIDI/SoundFont writes.
        result.cancelled = True
        return result

    if settings.export_vgm:
        vgm_target = os.path.splitext(target)[0] + ".vgm"
        try:
            messages = write_vgm(vgm_target, notes, channels, duration,
                                 settings.extensions)
            result.vgm_path = vgm_target
            result.warnings.extend(messages)
        except Exception as error:
            result.warnings.append("VGM export failed: %s" % error)

    # A source that carries its own instruments also hands over the MIDI and
    # SoundFont it was described by. Nothing is bundled: these come from the
    # file the user opened, and they are written only after the render finished.
    if not cancelled():
        try:
            result.assets = importers.extract_assets(source, directory, stem)
        except Exception as error:
            result.warnings.append("could not write the source MIDI/SoundFont: %s" % error)

    result.notes = notes
    result.tempo = float(getattr(analysis, "tempo", 0.0) or 120.0)
    result.kept = len(notes)
    result.left_out = stats.simplified
    result.dropped = stats.dropped
    result.thinned = stats.voices_thinned
    result.seconds = duration
    result.voices = len(stats.per_channel_notes)
    result.channels = dict(sorted(stats.per_channel_notes.items()))
    result.stats = stats
    result.waves = dict(stats.waves)
    result.render_seconds = time.time() - started
    try:
        # a diagnosis is a courtesy: never let it fail a conversion
        result.advice = _advice(result, stats, grouped, stems, duration, song)
    except Exception:
        result.advice = []
    report("Done", 1.0)
    return result


def drum_kit(source: str, notes, sampled_drums: bool = True,
             builtin_drums: bool = False):
    """Which percussion to play: the game's own, or the built-in kit.

    A DS ROM's bank holds the drum samples the game itself uses — a kick, a snare,
    hats, toms, cymbals, one per key. Playing those makes a converted song sound
    like *that game*, rather than like every other song converted here. A MIDI file
    has no bank, and a bank can be missing a piece, so the built-in kit fills the
    gaps. With sampled drums switched off this returns nothing at all: the drums
    fall back to the noise channel, which is what that switch is for.
    """
    carrying = importers.bank_of(source)
    measured = None
    if carrying is not None:
        try:
            measured = samples.from_bank(*carrying)
        except Exception:
            measured = None
    if measured is not None:
        # What each key *is* comes from the sample, so it is worth knowing even
        # when the hits will be played by the built-in kit or the noise channel.
        _retarget_drums(notes, measured)
    if not sampled_drums:
        return None, "the noise channel (sampled drums are switched off)"
    if builtin_drums:
        return samples.builtin(), "the built-in kit (the game's own kit is switched off)"
    if measured is None:
        if carrying is None:
            return None, samples.builtin().source
        return None, "the built-in kit (this file's bank has no drum kit in it)"
    return samples.merged_with_builtin(measured), measured.source


def _retarget_drums(notes, kit: "samples.Kit") -> None:
    """Point each hit at the piece its *sample* turned out to be.

    The arranger names a hit from the key the file wrote, and a game's kit is keyed
    its own way, so that name is a guess. The kit measured every sample, so this is
    where the guess is corrected: key 60 that measured as a kick is played as the
    kick. The noise-channel fallback is corrected with it, so switching sampled
    drums off does not undo the fix.
    """
    if not kit.key_map:
        return
    for note in notes:
        if note.role != "drum":
            continue
        key = note.bank_pitch if note.bank_pitch >= 0 else note.pitch
        name = kit.key_map.get(key)
        if not name:
            continue
        note.drum = name
        note.noise_period, note.noise_short = samples.noise_for(name)


def _convert_samples(source: str, song, analysis, settings: "Settings",
                     result: Result, target: str, keep_in_memory: bool,
                     report, started: float, directory: str, stem: str,
                     cancel_event=None) -> Result:
    """Render the song on the archive's own instruments instead of a chip.

    This is the answer to "it sounds nothing like the song": nothing is
    translated, so nothing can be translated badly. It is not 8-bit and does not
    pretend to be — the file name says ``[ds]`` rather than ``[nes]``.
    """
    import time

    from .render import RenderOptions, wav_bytes

    def cancelled():
        return cancel_event is not None and cancel_event.is_set()

    def stopped():
        result.ok = False
        result.cancelled = True
        result.error = "Conversion stopped"
        return result

    if cancelled():
        return stopped()
    carrying = importers.bank_of(source)
    if carrying is None:
        result.ok = False
        result.error = ("the game's own samples only exist in a Nintendo DS file "
                        "(a .nds or a .sdat); this file has none, so switch the "
                        "samples off to convert it to a chip")
        return result
    archive, bank_index = carrying

    options = settings.sample_options()
    options.cancel_event = cancel_event
    report("Playing the game's own instruments", 0.45)
    try:
        rendered = sampled.render_song(song, archive, bank_index, options)
    except sampled.Cancelled:
        return stopped()
    if cancelled():
        return stopped()
    if not rendered.notes_played:
        result.ok = False
        result.error = ("none of this song's instruments could be found in the "
                        "archive's bank")
        return result

    report("Writing the WAV", 0.9)
    wav_options = RenderOptions(rate=rendered.rate, bits=16,
                                stereo=bool(options.stereo), gain=1.0,
                                equalise=False, echo=False, limit=False,
                                compress=False)
    audio = wav_bytes(rendered.pcm, wav_options)
    if cancelled():
        return stopped()
    if directory:
        os.makedirs(directory, exist_ok=True)
    if keep_in_memory:
        result.wav_bytes = audio
    else:
        try:
            if not _write_atomic(target, audio, cancel_event):
                return stopped()
        except OSError as error:
            result.ok = False
            result.error = "could not write %s (%s)" % (target, error)
            return result

    # the pattern page shows the archive's tracks, one column each
    tracks = rendered.tracks or sampled.group_tracks(song.notes)
    for note in song.notes:
        note.channel = "trk %02d" % (int(note.part) + 1)
    result.wav_path = target
    if cancelled():
        result.cancelled = True
        return result
    try:
        result.assets = importers.extract_assets(source, directory, stem)
    except Exception as error:
        result.warnings.append("could not write the source MIDI/SoundFont: %s" % error)
    result.notes = song.notes
    result.tempo = float(getattr(analysis, "tempo", 0.0) or 120.0)
    result.kept = rendered.notes_played
    result.left_out = rendered.notes_skipped
    result.seconds = rendered.seconds
    result.voices = rendered.voices
    result.channels = {name: len(notes) for name, notes in tracks.items()}
    result.stats = Stats()
    result.stats.per_channel_notes = dict(result.channels)
    result.samples_mode = True
    result.tracks = list(tracks)
    result.render_seconds = time.time() - started
    result.advice = _sample_advice(rendered, song)
    report("Done", 1.0)
    return result


def _sample_advice(rendered, song) -> List[str]:
    """What to know about a sampled render: mostly that it is not a conversion."""
    lines: List[str] = []
    lines.append("the game's own instruments, not a chip — this is the soundtrack "
                 "as the ROM plays it")
    if rendered.notes_skipped:
        lines.append("%d note(s) had no instrument in the bank and were skipped"
                     % rendered.notes_skipped)
    if rendered.synthetic:
        lines.append("%d note(s) use the bank's square-wave instruments, which "
                     "have no sample to play" % rendered.synthetic)
    if rendered.peak_voices > max(1, rendered.voices):
        lines.append("%d note(s) sound at once on %d track(s) — the archive is "
                     "playing more than the game's player would"
                     % (rendered.peak_voices, rendered.voices))
    if getattr(song, "ds_song_count", 0) and song.ds_song_count > 1:
        lines.append("song '%s' of %d in this archive" % (song.ds_song,
                                                         song.ds_song_count))
    return lines


def _advice(result: Result, stats, grouped, stems, duration: float,
            song) -> List[str]:
    """The short list of reasons a converted song might not sound like itself.

    A conversion can be correct and still be unrecognisable — because the melody
    ended up under the drums, because the console ran out of voices in the middle
    of the tune, or because the file that was read is a three-second jingle rather
    than the song somebody meant to convert. The window shows the first of these
    and the command line can print them all.
    """
    lines: List[str] = []
    if stems:
        roles = mix.channel_roles(grouped)
        gains = mix.balance(stems, roles)
        levels = mix.role_levels(stems, roles, gains)
        heard = mix.audibility(levels)
        if heard and heard["gap"] < -2.0:
            lines.append("the melody sits %.0f dB under the rest of the mix"
                         % -heard["gap"])
    parts = len(getattr(song, "parts", lambda: {})()) if song else 0
    if stats.left_out.get("melody"):
        lines.append("%d melody note(s) were left out" % stats.left_out["melody"])
    elif stats.simplified:
        busy = "%d note(s) left out: every voice was busy" % stats.simplified
        if parts and parts > 4 and result.voices <= 4:
            busy += (" — this song has %d parts; CHIPS → ALL (--extensions "
                     "dual,pce) gives the console 12 voices" % parts)
        lines.append(busy)
    if stats.folded:
        lines.append("%d note(s) moved by whole octaves to fit the chip"
                     % stats.folded)
    if duration < 3.0:
        lines.append("only %.1f s of music — a jingle or a sound effect?"
                     % duration)
    # last, because it is information rather than a problem: which kit the drums
    # came from, so "it always sounds the same" has an answer on screen
    if getattr(result, "drum_source", ""):
        lines.append("drums: %s" % result.drum_source)
    return lines
