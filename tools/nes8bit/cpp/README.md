# chip8bit native C++

A from-scratch C++17 native implementation of the conversion workspace. The Windows
build uses only Win32, GDI, ComDlg32, and WinMM; it does not need Python, pygame, or
an external GUI toolkit.

## What is native

- Standard MIDI File reading (formats 0, 1 and 2), tempo maps, running status,
  program changes, source track/channel identity, and recovery of unterminated notes.
- Output chip/console groups: NES, 2x NES, PC Engine, VRC6, MMC5, FDS, N163, PSG,
  and DMC.
- A separate source-MIDI-channel selector. Filtering happens before arrangement,
  so the checkboxes control actual notes rather than just the display.
- Important-part preservation: melody, bass, and drums are allocated first. When
  they overlap, the renderer arpeggiates them instead of silently deleting them.
  Non-important notes that cannot fit are reported explicitly.
- Independent channel gains and a uniform peak safeguard only. There is no
  role-based ducking, automatic equalizer, or compressor muting other channels.
- Background conversion with STOP/cancellation and atomic WAV replacement.
- A dark Win32/GDI workspace with source-channel checkboxes, output-group
  checkboxes, conversion report, playback, and save-as controls.

The standalone native converter currently reads Standard MIDI Files. The existing
Python `chip8bit.py` application remains available for the VGM/GYM/Nintendo DS/ROM
workflows while those readers are ported; native MIDI conversion does not invoke
Python.

## Build on Windows

From this directory, with CMake and Visual Studio 2022 available:

```bat
cmake -S . -B build -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

The application is `build/Release/chip8bit-native.exe`. Running it without
arguments opens the native dark window. The same executable also provides the
portable command-line frontend with `--cli`.

## Build and test on another platform

The conversion core and CLI are portable C++17. A GUI toolkit is not required for
the core tests:

```sh
make test
make
./build/chip8bit-native --cli song.mid --list-channels
./build/chip8bit-native --cli song.mid --output song.wav --groups nes,pce --midi-channels 1,2,10
```

The Win32 window is intentionally compiled only on Windows. No GUI or audio
library is downloaded by the build.
