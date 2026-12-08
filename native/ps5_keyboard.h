// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "app.h"
#include "core/input.hpp"

#include <SDL.h>
#include <algorithm>
#include <array>
#include <codecvt>
#include <cstddef>
#include <locale>

namespace ps5_keyboard {
// Console keyboard state layout as used by the PS5 SDL keyboard backend.
struct KeyboardState {
    std::uint64_t reserved0[2];
    std::uint8_t available;
    std::uint32_t reserved1[2];
    std::uint32_t modifiers;
    std::uint16_t keys[16];
    std::uint64_t reserved2[4];
};
struct DialogParams {
    int user, type;
    std::uint64_t languages;
    int enter_label, input_method;
    int (*filter)(char16_t*, std::uint32_t*, const char16_t*, std::uint32_t);
    std::uint32_t options, max_length;
    char16_t* text;
    float x, y;
    int horizontal_align, vertical_align;
    const char16_t* placeholder;
    const char16_t* title;
    std::uint8_t reserved[16];
};
struct DialogResult {
    int outcome;
    std::uint8_t reserved[12];
};
static_assert(sizeof(KeyboardState) == 96 && offsetof(KeyboardState, keys) == 32);
static_assert(sizeof(DialogParams) == 96 && offsetof(DialogParams, text) == 40);
static_assert(sizeof(DialogResult) == 16);

extern "C" {
int sceKeyboardInit();
int sceKeyboardOpen(int user, int type, int index, void* param);
int sceKeyboardReadState(int handle, KeyboardState* state);
int sceKeyboardClose(int handle);
int sceImeDialogInit(const DialogParams*, void*);
int sceImeDialogGetStatus();
int sceImeDialogGetResult(DialogResult*);
int sceImeDialogAbort();
int sceImeDialogTerm();
}

class Input {
public:
    explicit Input(int modules) : ime_ready_((modules & 1) != 0) {
        if (modules & 2) {
            const int result = sceKeyboardInit();
            keyboard_ready_ = result == 0;
            dlog("native keyboard: initialize=0x%x", unsigned(result));
        }
    }

    ~Input() {
        if (dialog_user_ >= 0) {
            sceImeDialogAbort();
            sceImeDialogTerm();
        }
        if (handle_ >= 0) sceKeyboardClose(handle_);
    }

    hui::InputFrame poll_keys(int user, std::uint64_t now, bool blocked) {
        if (user != keyboard_user_) {
            if (handle_ >= 0) sceKeyboardClose(handle_);
            keyboard_user_ = user;
            handle_ = -1;
            next_open_ = 0;
            tracker_ = {};
        }
        if (keyboard_ready_ && user >= 0 && handle_ < 0 && now >= next_open_) {
            std::uint64_t options = 0;
            handle_ = sceKeyboardOpen(user, 0, 0, &options);
            next_open_ = now + 2000000;
            if (handle_ >= 0) dlog("native keyboard: opened");
        }
        hui::PadSample sample;
        sample.timestamp_us = now;
        if (!blocked && handle_ >= 0) {
            KeyboardState state{};
            if (sceKeyboardReadState(handle_, &state) == 0 && state.available) {
                sample.connected = true;
                for (const auto key : state.keys) sample.buttons |= pad_button(key);
                constexpr std::uint32_t kCtrlAltGuiModifiers = 0xdd;
                if (state.modifiers & kCtrlAltGuiModifiers) sample.buttons = 0;
            }
        }
        return tracker_.update(std::span(&sample, 1), now);
    }

    // Returns true while the dialog owns focus, including the closing frame.
    bool poll_search(App& app, int user) {
        constexpr int kRunning = 1, kFinished = 2, kAccepted = 0, kSearchLabel = 2;
        if (dialog_user_ >= 0) {
            const bool abandoned = user != dialog_user_ || !app.text_entry_active() ||
                app.input_opened_ != attempted_request_;
            if (abandoned && sceImeDialogGetStatus() == kRunning) sceImeDialogAbort();
            const int status = sceImeDialogGetStatus();
            if (status == kRunning) return true;

            DialogResult result{};
            const bool have_result = status == kFinished && sceImeDialogGetResult(&result) == 0;
            sceImeDialogTerm();
            dialog_user_ = -1;
            app.system_keyboard_visible = false;
            if (!abandoned && have_result && result.outcome == kAccepted) {
                const auto end = std::find(text_.begin(), text_.end(), char16_t{});
                try {
                    app.replace_input(converter_.to_bytes(text_.data(), text_.data() + (end - text_.begin())));
                    app.input_submit();
                } catch (const std::range_error&) {
                    dlog("native Search keyboard: invalid text result");
                }
            } else if (!abandoned && !have_result) {
                dlog("native Search keyboard: no result, status=%d", status);
            }
            return true;
        }

        if (!app.input_requests_system_keyboard) return false;
        app.input_requests_system_keyboard = false;
        if (!ime_ready_ || user < 0 || !app.text_entry_active()) return false;
        attempted_request_ = app.input_opened_;
        std::u16string initial;
        try {
            initial = converter_.from_bytes(app.input_value);
        } catch (const std::range_error&) {
            return false;
        }
        if (initial.size() >= text_.size()) return false;
        text_.fill(0);
        std::copy(initial.begin(), initial.end(), text_.begin());
        params_ = {};
        params_.user = user;
        params_.enter_label = kSearchLabel;
        params_.text = text_.data();
        params_.max_length = text_.size() - 1;
        const int result = sceImeDialogInit(&params_, nullptr);
        dlog("native Search keyboard: open=0x%x", unsigned(result));
        if (result != 0) return false;
        dialog_user_ = user;
        app.system_keyboard_visible = true;
        return true;
    }

private:
    static std::uint32_t pad_button(std::uint16_t key) {
        using namespace hui::pad_bits;
        switch (key) {
        case SDL_SCANCODE_UP: case SDL_SCANCODE_I: return kUp;
        case SDL_SCANCODE_DOWN: case SDL_SCANCODE_K: return kDown;
        case SDL_SCANCODE_LEFT: case SDL_SCANCODE_J: return kLeft;
        case SDL_SCANCODE_RIGHT: case SDL_SCANCODE_L: return kRight;
        case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: case SDL_SCANCODE_SPACE: return kCross;
        case SDL_SCANCODE_ESCAPE: case SDL_SCANCODE_BACKSPACE: return kCircle;
        case SDL_SCANCODE_TAB: case SDL_SCANCODE_O: return kOptions;
        case SDL_SCANCODE_T: return kTriangle;
        case SDL_SCANCODE_S: return kSquare;
        case SDL_SCANCODE_Q: return kL1;
        case SDL_SCANCODE_E: return kR1;
        case SDL_SCANCODE_1: return kL2;
        case SDL_SCANCODE_3: return kR2;
        default: return 0;
        }
    }

    bool ime_ready_, keyboard_ready_ = false;
    int keyboard_user_ = -1, handle_ = -1, dialog_user_ = -1;
    std::uint64_t next_open_ = 0;
    double attempted_request_ = -1;
    hui::InputTracker tracker_;
    std::array<char16_t, 513> text_{};
    DialogParams params_{};
    std::wstring_convert<std::codecvt_utf8_utf16<char16_t>, char16_t> converter_;
};
}
