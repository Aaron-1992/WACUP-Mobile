#ifdef _WIN32

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include "chip8bit/converter.hpp"
#include "chip8bit/midi.hpp"

#include <windows.h>
#include <commdlg.h>
#include <mmsystem.h>

#include <algorithm>
#include <atomic>
#include <cwchar>
#include <exception>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

using chip8bit::ConversionResult;
using chip8bit::Settings;
using chip8bit::Song;

constexpr int ID_OPEN = 1001;
constexpr int ID_CONVERT = 1002;
constexpr int ID_PLAY = 1003;
constexpr int ID_STOP = 1004;
constexpr int ID_SAVE = 1005;
constexpr int ID_SOURCE_BASE = 1100; // sixteen checkboxes
constexpr int ID_GROUP_BASE = 1200;  // nine checkboxes
constexpr int ID_OUTPUT_EDIT = 1300;
constexpr int ID_REPORT = 1301;
constexpr int ID_SOURCE_TITLE = 1400;
constexpr int ID_GROUP_TITLE = 1401;
constexpr int ID_OUTPUT_TITLE = 1402;
constexpr int ID_REPORT_TITLE = 1403;
constexpr int ID_STATUS = 1404;
constexpr int ID_HINT = 1405;
constexpr UINT WM_CONVERSION_DONE = WM_APP + 1;

const COLORREF BACKGROUND = RGB(13, 16, 18);
const COLORREF PANEL = RGB(25, 30, 32);
const COLORREF FIELD = RGB(10, 13, 15);
const COLORREF TEXT = RGB(226, 232, 218);
const COLORREF DIM = RGB(145, 157, 145);
const COLORREF ACCENT = RGB(112, 220, 160);

std::wstring widen(const std::string& text) {
    if (text.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(),
                                         static_cast<int>(text.size()), nullptr, 0);
    if (size <= 0) return std::wstring(text.begin(), text.end());
    std::wstring result(size, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                        result.data(), size);
    return result;
}

std::string narrow(const std::wstring& text) {
    if (text.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(),
                                         static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    if (size <= 0) return std::string(text.begin(), text.end());
    std::string result(size, '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                        result.data(), size, nullptr, nullptr);
    return result;
}

struct NativeApp {
    HWND window = nullptr;
    HFONT font = nullptr;
    HBRUSH background = nullptr;
    HBRUSH panel = nullptr;
    HBRUSH field = nullptr;

    Song song;
    bool song_loaded = false;
    std::string input_path;
    std::string output_path;
    std::shared_ptr<ConversionResult> current_result;
    std::shared_ptr<ConversionResult> pending_result;
    std::mutex pending_mutex;
    std::thread worker;
    bool conversion_active = false;
    std::atomic<bool> cancel{false};

    std::vector<HWND> source_boxes;
    std::vector<HWND> group_boxes;
    std::vector<std::string> group_names{"nes", "dual", "pce", "vrc6", "mmc5",
                                         "fds", "n163", "psg", "dmc"};
};

NativeApp* app = nullptr;

HWND child(HWND parent, const wchar_t* class_name, const wchar_t* text,
           DWORD style, int id, DWORD extended_style = 0) {
    return CreateWindowExW(extended_style, class_name, text,
                           WS_CHILD | WS_VISIBLE | WS_TABSTOP | style, 0, 0, 1, 1,
                           parent, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                           GetModuleHandleW(nullptr), nullptr);
}

HWND button(HWND parent, const wchar_t* text, int id, bool checkbox = false) {
    HWND result = child(parent, L"BUTTON", text,
                        checkbox ? BS_AUTOCHECKBOX : BS_PUSHBUTTON, id);
    if (app && app->font) SendMessageW(result, WM_SETFONT, reinterpret_cast<WPARAM>(app->font), TRUE);
    return result;
}

HWND label(HWND parent, const wchar_t* text, int id) {
    HWND result = child(parent, L"STATIC", text, SS_LEFT, id);
    if (app && app->font) SendMessageW(result, WM_SETFONT, reinterpret_cast<WPARAM>(app->font), TRUE);
    return result;
}

void set_text(HWND control, const std::string& text) {
    if (control) SetWindowTextW(control, widen(text).c_str());
}

void status(NativeApp& state, const std::string& text, bool error = false) {
    set_text(GetDlgItem(state.window, ID_STATUS), text);
    if (error) MessageBoxW(state.window, widen(text).c_str(), L"chip8bit", MB_OK | MB_ICONERROR);
}

std::string default_output(const std::string& input) {
    const std::filesystem::path source(input);
    return (source.parent_path() / (source.stem().string() + " [native].wav")).string();
}

void update_report(NativeApp& state) {
    std::string text;
    if (!state.song_loaded) {
        text = "Open a Standard MIDI File to begin.\n\n"
               "The source list selects MIDI channels to keep. Output groups select hardware voices.\n"
               "Melody, bass, and drums are protected; independent channel levels are summed without ducking.";
    } else {
        text = "File: " + state.input_path + "\n";
        text += "Source notes: " + std::to_string(state.song.notes.size()) + "\n";
        if (state.current_result) {
            const ConversionResult& result = *state.current_result;
            text += "Kept: " + std::to_string(result.kept_notes) +
                    "  omitted: " + std::to_string(result.omitted_notes) +
                    "  filtered: " + std::to_string(result.filtered_notes) +
                    "  shared: " + std::to_string(result.shared_notes) + "\n";
            for (const std::string& warning : result.warnings) text += "• " + warning + "\n";
        } else {
            text += "Choose source channels and output groups, then press CONVERT.\n";
        }
        text += "\nImportant parts are allocated first. If they overlap, the native renderer arpeggiates them instead of deleting them.\n";
    }
    set_text(GetDlgItem(state.window, ID_REPORT), text);
}

void update_controls(NativeApp& state) {
    EnableWindow(GetDlgItem(state.window, ID_CONVERT),
                 state.song_loaded && !state.conversion_active);
    const bool ready = state.current_result && !state.conversion_active;
    EnableWindow(GetDlgItem(state.window, ID_PLAY), ready);
    EnableWindow(GetDlgItem(state.window, ID_SAVE), ready);
    EnableWindow(GetDlgItem(state.window, ID_STOP), state.conversion_active || ready);
}

void refresh_source_boxes(NativeApp& state) {
    for (int channel = 0; channel < 16; ++channel) {
        HWND box = state.source_boxes[channel];
        const int count = state.song.channel_note_counts[channel];
        const std::string text = count
            ? "CH " + std::string(channel + 1 < 10 ? "0" : "") + std::to_string(channel + 1) +
              "  " + std::to_string(count) + " notes"
            : "CH " + std::string(channel + 1 < 10 ? "0" : "") + std::to_string(channel + 1) + "  —";
        set_text(box, text);
        EnableWindow(box, count > 0);
        SendMessageW(box, BM_SETCHECK, count > 0 ? BST_CHECKED : BST_UNCHECKED, 0);
    }
}

void load_file(NativeApp& state, const std::string& path) {
    PlaySoundW(nullptr, nullptr, 0);
    try {
        Song loaded = chip8bit::read_midi_file(path);
        state.song = std::move(loaded);
        state.song_loaded = true;
        state.input_path = path;
        state.output_path = default_output(path);
        state.current_result.reset();
        set_text(GetDlgItem(state.window, ID_OUTPUT_EDIT), state.output_path);
        refresh_source_boxes(state);
        update_report(state);
        update_controls(state);
        status(state, "MIDI loaded — choose channels and convert");
    } catch (const std::exception& error) {
        state.song_loaded = false;
        status(state, error.what(), true);
    }
}

bool choose_input(NativeApp& state) {
    wchar_t path[MAX_PATH] = {};
    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = state.window;
    dialog.lpstrFile = path;
    dialog.nMaxFile = MAX_PATH;
    dialog.lpstrFilter = L"MIDI files (*.mid;*.midi)\0*.mid;*.midi\0All files (*.*)\0*.*\0";
    dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    dialog.lpstrDefExt = L"mid";
    if (!GetOpenFileNameW(&dialog)) return false;
    load_file(state, narrow(path));
    return true;
}

bool choose_output(NativeApp& state) {
    wchar_t path[MAX_PATH] = {};
    const std::wstring initial = widen(state.output_path.empty()
                                       ? default_output(state.input_path) : state.output_path);
    wcsncpy_s(path, MAX_PATH, initial.c_str(), _TRUNCATE);
    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = state.window;
    dialog.lpstrFile = path;
    dialog.nMaxFile = MAX_PATH;
    dialog.lpstrFilter = L"WAV audio (*.wav)\0*.wav\0All files (*.*)\0*.*\0";
    dialog.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    dialog.lpstrDefExt = L"wav";
    if (!GetSaveFileNameW(&dialog)) return false;
    state.output_path = narrow(path);
    set_text(GetDlgItem(state.window, ID_OUTPUT_EDIT), state.output_path);
    return true;
}

Settings read_settings(NativeApp& state, std::string& error) {
    Settings settings;
    settings.groups.clear();
    for (std::size_t index = 0; index < state.group_boxes.size(); ++index) {
        if (SendMessageW(state.group_boxes[index], BM_GETCHECK, 0, 0) == BST_CHECKED) {
            settings.groups.push_back(state.group_names[index]);
        }
    }
    settings.midi_channels.clear();
    for (int channel = 0; channel < 16; ++channel) {
        if (state.song.channel_note_counts[channel] > 0 &&
            SendMessageW(state.source_boxes[channel], BM_GETCHECK, 0, 0) == BST_CHECKED) {
            settings.midi_channels.insert(channel);
        }
    }
    if (settings.groups.empty()) error = "Select at least one output chip or console group.";
    else if (settings.midi_channels.empty()) error = "Select at least one source MIDI channel to keep.";
    return settings;
}

void conversion_finished(NativeApp& state) {
    if (state.worker.joinable()) state.worker.join();
    state.conversion_active = false;
    {
        std::lock_guard<std::mutex> lock(state.pending_mutex);
        state.current_result = state.pending_result;
        state.pending_result.reset();
    }
    update_controls(state);
    update_report(state);
    if (state.current_result && state.current_result->ok) {
        status(state, "Conversion complete — PLAY or SAVE WAV");
    } else if (state.cancel.load()) {
        status(state, "Conversion stopped; the previous WAV was not replaced");
    } else {
        status(state, state.current_result ? state.current_result->error : "Conversion failed", true);
    }
}

void start_conversion(NativeApp& state) {
    if (state.conversion_active || !state.song_loaded) return;
    std::string error;
    Settings settings = read_settings(state, error);
    if (!error.empty()) { status(state, error, true); return; }
    wchar_t path[MAX_PATH] = {};
    SetDlgItemTextW(state.window, ID_OUTPUT_EDIT, widen(state.output_path).c_str());
    GetDlgItemTextW(state.window, ID_OUTPUT_EDIT, path, MAX_PATH);
    state.output_path = narrow(path);
    if (state.output_path.empty()) state.output_path = default_output(state.input_path);

    state.cancel.store(false);
    state.conversion_active = true;
    state.current_result.reset();
    update_controls(state);
    update_report(state);
    status(state, "Converting — STOP cancels without replacing the old WAV");
    try {
        state.worker = std::thread([&state, song = state.song, settings, output = state.output_path]() {
            auto result = std::make_shared<ConversionResult>();
            try {
                *result = chip8bit::convert_song(song, settings, &state.cancel);
                if (result->ok) {
                    std::string write_error;
                    if (!chip8bit::write_wav_atomic(output, result->samples, result->sample_rate,
                                                    &state.cancel, &write_error)) {
                        result->ok = false;
                        result->error = write_error;
                    }
                }
            } catch (const std::exception& exception) {
                result->ok = false;
                result->error = exception.what();
            } catch (...) {
                result->ok = false;
                result->error = "Unknown native conversion error";
            }
            {
                std::lock_guard<std::mutex> lock(state.pending_mutex);
                state.pending_result = result;
            }
            PostMessageW(state.window, WM_CONVERSION_DONE, 0, 0);
        });
    } catch (const std::exception& exception) {
        state.conversion_active = false;
        status(state, exception.what(), true);
        update_controls(state);
    }
}

void save_result(NativeApp& state) {
    if (!state.current_result || !state.current_result->ok || state.conversion_active) return;
    if (!choose_output(state)) return;
    std::string error;
    if (!chip8bit::write_wav_atomic(state.output_path, state.current_result->samples,
                                    state.current_result->sample_rate, nullptr, &error)) {
        status(state, error, true);
        return;
    }
    status(state, "WAV saved to " + state.output_path);
}

void layout(NativeApp& state) {
    if (state.source_boxes.size() != 16 || state.group_boxes.size() != 9) return;
    RECT client{};
    GetClientRect(state.window, &client);
    const int width = client.right;
    const int height = client.bottom;
    const int margin = 18;
    const int gap = 8;
    auto move = [&](int id, int x, int y, int w, int h) {
        if (HWND control = GetDlgItem(state.window, id)) MoveWindow(control, x, y, w, h, TRUE);
    };
    move(ID_OPEN, margin, 46, 132, 32);
    move(ID_CONVERT, margin + 140, 46, 132, 32);
    move(ID_PLAY, margin + 280, 46, 100, 32);
    move(ID_STOP, margin + 388, 46, 90, 32);
    move(ID_SAVE, margin + 486, 46, 120, 32);

    const int left_width = std::max(270, width * 30 / 100);
    const int right_x = margin + left_width + 22;
    const int right_width = std::max(260, width - right_x - margin);
    move(ID_SOURCE_TITLE, margin, 94, left_width, 22);
    move(ID_GROUP_TITLE, right_x, 94, right_width, 22);
    for (int channel = 0; channel < 16; ++channel) {
        const int column = channel / 8;
        const int row = channel % 8;
        const int box_width = (left_width - gap) / 2;
        MoveWindow(state.source_boxes[channel], margin + column * (box_width + gap),
                   124 + row * 30, box_width, 25, TRUE);
    }
    for (std::size_t index = 0; index < state.group_boxes.size(); ++index) {
        const int column = static_cast<int>(index) / 5;
        const int row = static_cast<int>(index) % 5;
        const int box_width = (right_width - gap) / 2;
        MoveWindow(state.group_boxes[index], right_x + column * (box_width + gap),
                   124 + row * 30, box_width, 25, TRUE);
    }
    move(ID_HINT, right_x, 292, right_width, 100);

    move(ID_OUTPUT_TITLE, margin, height - 166, width - margin * 2, 20);
    move(ID_OUTPUT_EDIT, margin, height - 142, width - margin * 2, 28);
    move(ID_REPORT_TITLE, margin, height - 105, width - margin * 2, 20);
    move(ID_REPORT, margin, height - 82, width - margin * 2, 56);
    move(ID_STATUS, margin, height - 25, width - margin * 2, 20);
}

void create_controls(NativeApp& state) {
    button(state.window, L"OPEN MIDI…", ID_OPEN);
    button(state.window, L"CONVERT", ID_CONVERT);
    button(state.window, L"PLAY", ID_PLAY);
    button(state.window, L"STOP", ID_STOP);
    button(state.window, L"SAVE WAV…", ID_SAVE);
    label(state.window, L"SOURCE MIDI CHANNELS — select what to keep", ID_SOURCE_TITLE);
    label(state.window, L"OUTPUT CHIP / CONSOLE GROUPS", ID_GROUP_TITLE);
    for (int channel = 0; channel < 16; ++channel) {
        state.source_boxes.push_back(button(state.window, L"CH", ID_SOURCE_BASE + channel, true));
    }
    const wchar_t* names[] = {L"NES", L"2x NES", L"PC ENGINE", L"VRC6", L"MMC5",
                              L"FDS", L"N163", L"PSG", L"DMC"};
    for (std::size_t index = 0; index < state.group_names.size(); ++index) {
        HWND box = button(state.window, names[index], ID_GROUP_BASE + static_cast<int>(index), true);
        if (index == 0) SendMessageW(box, BM_SETCHECK, BST_CHECKED, 0);
        state.group_boxes.push_back(box);
    }
    label(state.window, L"Important parts are protected. Channels keep independent levels; no automatic ducking.",
          ID_HINT);
    label(state.window, L"OUTPUT WAV", ID_OUTPUT_TITLE);
    HWND output = child(state.window, L"EDIT", L"", ES_AUTOHSCROLL, ID_OUTPUT_EDIT);
    SendMessageW(output, EM_SETLIMITTEXT, MAX_PATH - 1, 0);
    label(state.window, L"CONVERSION REPORT", ID_REPORT_TITLE);
    child(state.window, L"EDIT", L"", ES_MULTILINE | ES_READONLY |
          ES_AUTOVSCROLL | WS_VSCROLL, ID_REPORT, WS_EX_CLIENTEDGE);
    label(state.window, L"Ready", ID_STATUS);
}

LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (!app && message != WM_CREATE) return DefWindowProcW(window, message, wparam, lparam);
    NativeApp& state = *app;
    switch (message) {
    case WM_CREATE: {
        state.window = window;
        state.font = CreateFontW(18, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                 DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                 CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
        // Brushes are created before the window class is registered.
        create_controls(state);
        layout(state);
        update_report(state);
        update_controls(state);
        return 0;
    }
    case WM_SIZE:
        layout(state);
        return 0;
    case WM_GETMINMAXINFO: {
        auto* info = reinterpret_cast<MINMAXINFO*>(lparam);
        info->ptMinTrackSize.x = 900;
        info->ptMinTrackSize.y = 650;
        return 0;
    }
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        HDC dc = BeginPaint(window, &paint);
        RECT client{};
        GetClientRect(window, &client);
        FillRect(dc, &client, state.background);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, TEXT);
        const wchar_t* title = L"chip8bit / NATIVE CONVERSION STUDIO";
        TextOutW(dc, 20, 14, title, static_cast<int>(wcslen(title)));
        SetTextColor(dc, ACCENT);
        RECT accent{20, 37, client.right - 20, 39};
        FillRect(dc, &accent, state.panel);
        EndPaint(window, &paint);
        return 0;
    }
    case WM_CTLCOLORBTN:
    case WM_CTLCOLORSTATIC: {
        HDC dc = reinterpret_cast<HDC>(wparam);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, TEXT);
        SetBkColor(dc, BACKGROUND);
        return reinterpret_cast<LRESULT>(state.background);
    }
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX: {
        HDC dc = reinterpret_cast<HDC>(wparam);
        SetBkMode(dc, OPAQUE);
        SetBkColor(dc, FIELD);
        SetTextColor(dc, TEXT);
        return reinterpret_cast<LRESULT>(state.field);
    }
    case WM_COMMAND: {
        const int id = LOWORD(wparam);
        const int notification = HIWORD(wparam);
        if (id == ID_OPEN && notification == BN_CLICKED) choose_input(state);
        else if (id == ID_CONVERT && notification == BN_CLICKED) start_conversion(state);
        else if (id == ID_PLAY && notification == BN_CLICKED && state.current_result) {
            if (PlaySoundW(widen(state.output_path).c_str(), nullptr, SND_ASYNC | SND_NODEFAULT)) {
                status(state, "Playing " + state.output_path);
            } else status(state, "Could not play the converted WAV", true);
        } else if (id == ID_STOP && notification == BN_CLICKED) {
            if (state.conversion_active) {
                state.cancel.store(true);
                status(state, "Stopping conversion…");
            } else {
                PlaySoundW(nullptr, nullptr, 0);
                status(state, "Playback stopped");
            }
        } else if (id == ID_SAVE && notification == BN_CLICKED) save_result(state);
        return 0;
    }
    case WM_CONVERSION_DONE:
        conversion_finished(state);
        return 0;
    case WM_CLOSE:
        state.cancel.store(true);
        PlaySoundW(nullptr, nullptr, 0);
        if (state.worker.joinable()) state.worker.join();
        DestroyWindow(window);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    default:
        break;
    }
    if (message >= WM_CTLCOLORBTN && message <= WM_CTLCOLORLISTBOX) return 0;
    return DefWindowProcW(window, message, wparam, lparam);
}

} // namespace

int run_native_ui() {
    NativeApp state;
    app = &state;
    state.background = CreateSolidBrush(BACKGROUND);
    state.panel = CreateSolidBrush(PANEL);
    state.field = CreateSolidBrush(FIELD);
    const wchar_t* class_name = L"Chip8bitNativeWindow";
    WNDCLASSEXW window_class{};
    window_class.cbSize = sizeof(window_class);
    window_class.lpfnWndProc = window_proc;
    window_class.hInstance = GetModuleHandleW(nullptr);
    window_class.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    window_class.hbrBackground = state.background;
    window_class.lpszClassName = class_name;
    RegisterClassExW(&window_class);

    state.window = CreateWindowExW(0, class_name, L"chip8bit — Native Conversion Studio",
                                   WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                                   1200, 840, nullptr, nullptr,
                                   GetModuleHandleW(nullptr), nullptr);
    if (!state.window) {
        app = nullptr;
        return 1;
    }
    ShowWindow(state.window, SW_SHOW);
    UpdateWindow(state.window);
    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    state.cancel.store(true);
    if (state.worker.joinable()) state.worker.join();
    if (state.font) DeleteObject(state.font);
    if (state.background) DeleteObject(state.background);
    if (state.panel) DeleteObject(state.panel);
    if (state.field) DeleteObject(state.field);
    app = nullptr;
    return static_cast<int>(message.wParam);
}

#endif // _WIN32
