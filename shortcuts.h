#pragma once

#include <windows.h>

#include <array>
#include <cwctype>
#include <sstream>
#include <string>
#include <utility>

enum Modifier : unsigned { ctrl = 1, win = 2, alt = 4, shift = 8 };

struct Shortcut {
    unsigned modifiers{};
    WORD key{};
    bool operator==(const Shortcut&) const = default;
};

inline Shortcut parseShortcut(std::wstring text) {
    for (auto& ch : text) ch = static_cast<wchar_t>(std::towupper(ch));
    std::wistringstream tokens(text);
    Shortcut shortcut;
    std::wstring token;
    while (std::getline(tokens, token, L'+')) {
        const auto first = token.find_first_not_of(L" \t");
        if (first == std::wstring::npos) return {};
        token = token.substr(first, token.find_last_not_of(L" \t") - first + 1);
        unsigned modifier = 0;
        if (token == L"CTRL") modifier = ctrl;
        if (token == L"WIN") modifier = win;
        if (token == L"ALT") modifier = alt;
        if (token == L"SHIFT") modifier = shift;
        if (modifier) {
            if (shortcut.modifiers & modifier) return {};
            shortcut.modifiers |= modifier;
            continue;
        }
        if (shortcut.key) return {};
        if (token == L"SPACE") shortcut.key = VK_SPACE;
        else if (token.size() == 1 && ((token[0] >= L'A' && token[0] <= L'Z') ||
                                      (token[0] >= L'0' && token[0] <= L'9'))) shortcut.key = token[0];
        else if (token.size() >= 2 && token.size() <= 3 && token[0] == L'F' &&
                 token.find_first_not_of(L"0123456789", 1) == std::wstring::npos) {
            const int number = std::stoi(token.substr(1));
            if (number < 1 || number > 24) return {};
            shortcut.key = static_cast<WORD>(VK_F1 + number - 1);
        } else return {};
    }
    if (!(shortcut.modifiers & (ctrl | win | alt))) return {};
    if (!shortcut.key && !(shortcut.modifiers & (shortcut.modifiers - 1))) return {};
    return shortcut;
}

inline std::wstring shortcutLabel(Shortcut shortcut) {
    std::wstring label;
    const std::pair<unsigned, const wchar_t*> names[] = {
        {ctrl, L"Ctrl"}, {win, L"Win"}, {alt, L"Alt"}, {shift, L"Shift"}
    };
    for (const auto& [bit, name] : names) {
        if (shortcut.modifiers & bit) {
            if (!label.empty()) label += L" + ";
            label += name;
        }
    }
    if (shortcut.key) {
        label += L" + ";
        if (shortcut.key == VK_SPACE) label += L"Space";
        else if (shortcut.key >= VK_F1 && shortcut.key <= VK_F24)
            label += L"F" + std::to_wstring(shortcut.key - VK_F1 + 1);
        else label += static_cast<wchar_t>(shortcut.key);
    }
    return label;
}

enum class Action { none, startHold, finishHold, cancelHold, toggle, translate };

class ShortcutState {
public:
    struct Event {
        Action action{};
        bool swallow{};
        bool maskWin{};
    };

    Shortcut primary{ctrl | win, 0};
    Shortcut handsFree{ctrl | win, VK_SPACE};
    Shortcut translation{ctrl | win, 'T'};
    bool hold{};

    Event update(DWORD key, bool down, bool enabled) {
        if (key >= keys_.size()) return {};
        const unsigned before = modifiers();
        const bool wasDown = keys_[key];
        keys_[key] = down;
        const unsigned after = modifiers();
        if (key == swallowed_) {
            if (down) return {Action::none, true, false};
            swallowed_ = 0;
            keyedHold_ = false;
            const auto action = std::exchange(keyAction_, Action::none);
            return {action, true, bool((before | after) & win) && action != Action::none};
        }
        if (down && !wasDown && !isModifier(key) && enabled && !swallowed_) {
            Action action = match(key, after);
            if (action != Action::none) {
                if (action == Action::startHold) {
                    keyedHold_ = true;
                    keyAction_ = Action::finishHold;
                } else keyAction_ = action;
                swallowed_ = key;
            }
            if (modifierArmed_) {
                modifierArmed_ = false;
                if (hold) return {Action::cancelHold, swallowed_ != 0, false};
            }
            return {action == Action::startHold ? action : Action::none, swallowed_ == key, false};
        }
        if (!down && before != after && swallowed_ && keyedHold_) {
            keyedHold_ = false;
            keyAction_ = Action::none;
            return {Action::finishHold, false, bool(before & win)};
        }
        if (!down && swallowed_ && (key == VK_LWIN || key == VK_RWIN) && keyAction_ != Action::none)
            return {Action::none, false, true};
        if (isModifier(key) && !primary.key && before != after) {
            if (modifierArmed_) {
                modifierArmed_ = false;
                return {hold ? (down ? Action::cancelHold : Action::finishHold)
                             : (down ? Action::none : Action::toggle),
                        false, !down && bool(before & win)};
            }
            if (enabled && down && after == primary.modifiers && !otherKeysHeld()) {
                modifierArmed_ = true;
                return {hold ? Action::startHold : Action::none, false, false};
            }
        }
        return {};
    }

private:
    bool held(int left, int right) const { return keys_[left] || keys_[right]; }

    unsigned modifiers() const {
        unsigned result = 0;
        if (held(VK_LCONTROL, VK_RCONTROL)) result |= ctrl;
        if (held(VK_LWIN, VK_RWIN)) result |= win;
        if (held(VK_LMENU, VK_RMENU)) result |= alt;
        if (held(VK_LSHIFT, VK_RSHIFT)) result |= shift;
        return result;
    }

    static bool isModifier(DWORD key) {
        return key == VK_LWIN || key == VK_RWIN || (key >= VK_LSHIFT && key <= VK_RMENU);
    }

    bool otherKeysHeld() const {
        for (DWORD key = 0; key < keys_.size(); ++key) {
            if (keys_[key] && !isModifier(key)) return true;
        }
        return false;
    }

    Action match(DWORD key, unsigned modifiers) const {
        const Shortcut current{modifiers, static_cast<WORD>(key)};
        if (current == primary) return hold ? Action::startHold : Action::toggle;
        if (current == handsFree) return Action::toggle;
        if (current == translation) return Action::translate;
        return Action::none;
    }

    std::array<bool, 256> keys_{};
    bool modifierArmed_{};
    bool keyedHold_{};
    DWORD swallowed_{};
    Action keyAction_{};
};
