#include "runtime/bindable_keys.h"

#include <algorithm>
#include <iterator>

namespace nightcap::runtime {
namespace {

// Left out: Escape, which always closes what a key opens, and the left and
// right mouse buttons, which play the game.
constexpr BindableKey kKeys[] = {
    {4, "a", "A", 30},
    {5, "b", "B", 48},
    {6, "c", "C", 46},
    {7, "d", "D", 32},
    {8, "e", "E", 18},
    {9, "f", "F", 33},
    {10, "g", "G", 34},
    {11, "h", "H", 35},
    {12, "i", "I", 23},
    {13, "j", "J", 36},
    {14, "k", "K", 37},
    {15, "l", "L", 38},
    {16, "m", "M", 50},
    {17, "n", "N", 49},
    {18, "o", "O", 24},
    {19, "p", "P", 25},
    {20, "q", "Q", 16},
    {21, "r", "R", 19},
    {22, "s", "S", 31},
    {23, "t", "T", 20},
    {24, "u", "U", 22},
    {25, "v", "V", 47},
    {26, "w", "W", 17},
    {27, "x", "X", 45},
    {28, "y", "Y", 21},
    {29, "z", "Z", 44},
    {30, "1", "1", 2},
    {31, "2", "2", 3},
    {32, "3", "3", 4},
    {33, "4", "4", 5},
    {34, "5", "5", 6},
    {35, "6", "6", 7},
    {36, "7", "7", 8},
    {37, "8", "8", 9},
    {38, "9", "9", 10},
    {39, "0", "0", 11},
    {40, "enter", "Enter", 28},
    {42, "backspace", "Backspace", 14},
    {43, "tab", "Tab", 15},
    {44, "space", "Space", 57},
    {45, "minus", "-", 12},
    {46, "equals", "=", 13},
    {47, "left_bracket", "[", 26},
    {48, "right_bracket", "]", 27},
    {49, "backslash", "\\", 43},
    {51, "semicolon", ";", 39},
    {52, "apostrophe", "'", 40},
    {53, "grave", "`", 41},
    {54, "comma", ",", 51},
    {55, "period", ".", 52},
    {56, "slash", "/", 53},
    {57, "caps_lock", "Caps Lock", 58},
    {58, "f1", "F1", 59},
    {59, "f2", "F2", 60},
    {60, "f3", "F3", 61},
    {61, "f4", "F4", 62},
    {62, "f5", "F5", 63},
    {63, "f6", "F6", 64},
    {64, "f7", "F7", 65},
    {65, "f8", "F8", 66},
    {66, "f9", "F9", 67},
    {67, "f10", "F10", 68},
    {68, "f11", "F11", 87},
    {69, "f12", "F12", 88},
    {70, "print_screen", "Print Screen", 99},
    {71, "scroll_lock", "Scroll Lock", 70},
    {72, "pause", "Pause", 119},
    {73, "insert", "Insert", 110},
    {74, "home", "Home", 102},
    {75, "page_up", "Page Up", 104},
    {76, "delete", "Delete", 111},
    {77, "end", "End", 107},
    {78, "page_down", "Page Down", 109},
    {79, "right", "Right", 106},
    {80, "left", "Left", 105},
    {81, "down", "Down", 108},
    {82, "up", "Up", 103},
    {83, "num_lock", "Num Lock", 69},
    {84, "keypad_divide", "Keypad /", 98},
    {85, "keypad_multiply", "Keypad *", 55},
    {86, "keypad_minus", "Keypad -", 74},
    {87, "keypad_plus", "Keypad +", 78},
    {88, "keypad_enter", "Keypad Enter", 96},
    {89, "keypad_1", "Keypad 1", 79},
    {90, "keypad_2", "Keypad 2", 80},
    {91, "keypad_3", "Keypad 3", 81},
    {92, "keypad_4", "Keypad 4", 75},
    {93, "keypad_5", "Keypad 5", 76},
    {94, "keypad_6", "Keypad 6", 77},
    {95, "keypad_7", "Keypad 7", 71},
    {96, "keypad_8", "Keypad 8", 72},
    {97, "keypad_9", "Keypad 9", 73},
    {98, "keypad_0", "Keypad 0", 82},
    {99, "keypad_period", "Keypad .", 83},
    {100, "less_than", "<", 86},
    {101, "menu", "Menu", 127},
    {104, "f13", "F13", 183},
    {105, "f14", "F14", 184},
    {106, "f15", "F15", 185},
    {107, "f16", "F16", 186},
    {108, "f17", "F17", 187},
    {109, "f18", "F18", 188},
    {110, "f19", "F19", 189},
    {111, "f20", "F20", 190},
    {112, "f21", "F21", 191},
    {113, "f22", "F22", 192},
    {114, "f23", "F23", 193},
    {115, "f24", "F24", 194},
    {224, "left_ctrl", "Left Ctrl", 29},
    {225, "left_shift", "Left Shift", 42},
    {226, "left_alt", "Left Alt", 56},
    {227, "left_super", "Left Super", 125},
    {228, "right_ctrl", "Right Ctrl", 97},
    {229, "right_shift", "Right Shift", 54},
    {230, "right_alt", "Right Alt", 100},
    {231, "right_super", "Right Super", 126},
    {kMouseKeys + 2, "mouse_middle", "Middle mouse", 0},
    {kMouseKeys + 4, "mouse_4", "Mouse 4", 0},
    {kMouseKeys + 5, "mouse_5", "Mouse 5", 0},
};

template <typename Matches>
const BindableKey* Find(Matches matches) {
  const auto* found = std::find_if(std::begin(kKeys), std::end(kKeys), matches);
  return found == std::end(kKeys) ? nullptr : found;
}

}  // namespace

const BindableKey* FindKeyByCode(int code) {
  return Find([code](const BindableKey& key) { return key.code == code; });
}

const BindableKey* FindKeyByName(std::string_view name) {
  return Find([name](const BindableKey& key) { return key.name == name; });
}

const BindableKey* FindKeyByLinuxKey(int linux_key) {
  if (linux_key <= 0) return nullptr;
  return Find(
      [linux_key](const BindableKey& key) { return key.linux_key == linux_key; });
}

}  // namespace nightcap::runtime
