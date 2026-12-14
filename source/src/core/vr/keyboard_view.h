// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include <algorithm>
#include <cmath>
#include <string>
#include <string_view>
#include <vector>

#include "core/vr/vr_page.h"
#include "core/vr/vr_page_render.h"

// The headset keyboard (2026-12-10, the user: "I want #2 as well but not for typing a character
// name in character creation. We can use it for changing the password coop ... in the game's own
// settings"): the game's own text box is drawn only on the desktop window, so in the headset a
// page of keys takes its place, drawn like the VR settings page. Two uses: the Chalice Glyph box
// (Search by Chalice Glyph at the Ritual Altar; ime_dialog.cpp), and the co-op password row of the
// VR page's Co-op tab. Never the new hunter's name (that box is answered with a name, auto_name).
//
// Header-only and pure (tests/test_keyboard_view.cpp): the keys and where they sit (stage px of
// the page), moving the selection, typing. The page runtime owns it (vr_page_runtime.cpp), the
// render draws it (keyboard_render.cpp).
namespace VR::Keyboard {

enum class Purpose : unsigned char { Glyph, Password };

enum class KeyKind : unsigned char { Char, Space, Delete, Make, Cancel, Done };

struct Key {
    KeyKind kind{KeyKind::Char};
    char ch{0};          // Char: what it types
    std::string label;   // what it shows
    int row{0};
    float x0{0}, y0{0}, x1{0}, y1{0}; // stage px
    float Cx() const {
        return 0.5f * (x0 + x1);
    }
};

// A Chalice Glyph's letters (the game's: no l, o, 0 or 1).
inline constexpr std::string_view GlyphLetters = "abcdefghijkmnpqrstuvwxyz23456789";
inline constexpr int GlyphLength = 8;
inline constexpr int PasswordMax = 64;

// Where things sit (stage px): the text field under the title, the keys under it, all centred on
// the panel (vr_page_render.h PanelCentreX), above the help line.
inline constexpr float FieldCy = 345.0f;
inline constexpr float FieldH = 60.0f;
inline constexpr float KeysTop = 402.0f;
inline constexpr float KeyH = 62.0f;
inline constexpr float RowPitch = 76.0f;

struct Layout {
    int columns{8};
    float pitch{100.0f}; // a column's width
    float gap{12.0f};    // between keys
    std::vector<Key> keys;
};

namespace Detail {
struct Spec {
    KeyKind kind;
    char ch;
    const char* label;
    int span;
};
inline void AddRow(Layout& l, int row, const std::vector<Spec>& specs) {
    const float total = l.pitch * static_cast<float>(l.columns) - l.gap;
    const float x0 = Page::PanelCentreX - 0.5f * total;
    const float y0 = KeysTop + RowPitch * static_cast<float>(row);
    int col = 0;
    for (const Spec& s : specs) {
        Key k;
        k.kind = s.kind;
        k.ch = s.ch;
        k.label = s.label != nullptr ? std::string{s.label} : std::string(1, s.ch);
        k.row = row;
        k.x0 = x0 + l.pitch * static_cast<float>(col);
        k.x1 = k.x0 + l.pitch * static_cast<float>(s.span) - l.gap;
        k.y0 = y0;
        k.y1 = y0 + KeyH;
        l.keys.push_back(std::move(k));
        col += s.span;
    }
}
inline std::vector<Spec> Letters(std::string_view s) {
    std::vector<Spec> out;
    for (const char c : s) {
        out.push_back({KeyKind::Char, c, nullptr, 1});
    }
    return out;
}
} // namespace Detail

// The keys of each use. The glyph's: its 32 letters in order (8 x 4), then Cancel, Delete and
// Done. The password's: a keyboard's rows (digits, letters, '-', Space), then Cancel, Make one
// (the launcher's: three words and four digits), Delete and Done.
inline Layout MakeLayout(Purpose p) {
    using Detail::AddRow;
    using Detail::Letters;
    Layout l;
    if (p == Purpose::Glyph) {
        l.columns = 8;
        l.pitch = 100.0f;
        for (int r = 0; r < 4; ++r) {
            AddRow(l, r, Letters(GlyphLetters.substr(static_cast<size_t>(r) * 8, 8)));
        }
        AddRow(l, 4, {{KeyKind::Cancel, 0, "Cancel", 2},
                      {KeyKind::Delete, 0, "Delete", 3},
                      {KeyKind::Done, 0, "Done", 3}});
        return l;
    }
    l.columns = 10;
    l.pitch = 84.0f;
    AddRow(l, 0, Letters("1234567890"));
    AddRow(l, 1, Letters("qwertyuiop"));
    AddRow(l, 2, Letters("asdfghjkl-"));
    auto last = Letters("zxcvbnm");
    last.push_back({KeyKind::Space, ' ', "Space", 3});
    AddRow(l, 3, last);
    AddRow(l, 4, {{KeyKind::Cancel, 0, "Cancel", 2},
                  {KeyKind::Make, 0, "Make one", 3},
                  {KeyKind::Delete, 0, "Delete", 2},
                  {KeyKind::Done, 0, "Done", 3}});
    return l;
}

// What a press asks of the owner.
enum class Result : unsigned char { None, Done, Cancel, Make };

class Model {
public:
    // `max_len`: the box's own limit (the game's glyph box: 8).
    void Open(Purpose p, std::string text, int max_len) {
        purpose = p;
        layout = MakeLayout(p);
        limit = std::max(1, std::min(max_len, p == Purpose::Glyph ? GlyphLength : PasswordMax));
        value.clear();
        for (const char c : text) {
            Type(c);
        }
        focus = 0;
        hover = -1;
        if (static_cast<int>(value.size()) >= limit) {
            focus = IndexOf(KeyKind::Done);
        }
        dirty = true;
    }

    Purpose GetPurpose() const {
        return purpose;
    }
    const std::string& Text() const {
        return value;
    }
    int Limit() const {
        return limit;
    }
    const std::vector<Key>& Keys() const {
        return layout.keys;
    }
    int Focus() const {
        return focus;
    }
    int Hover() const {
        return hover;
    }
    bool TakeDirty() {
        const bool d = dirty;
        dirty = false;
        return d;
    }

    // One character as the box takes it: a glyph's letters only (capitals as small ones), a
    // password's letters, digits, '-' and single spaces (never first). False: not taken.
    bool Type(char c) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
        if (static_cast<int>(value.size()) >= limit) {
            return false;
        }
        if (purpose == Purpose::Glyph) {
            if (GlyphLetters.find(c) == std::string_view::npos) {
                return false;
            }
        } else if (c == ' ') {
            if (value.empty() || value.back() == ' ') {
                return false;
            }
        } else if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) {
            return false;
        }
        value += c;
        dirty = true;
        return true;
    }
    bool Delete() {
        if (value.empty()) {
            return false;
        }
        value.pop_back();
        dirty = true;
        return true;
    }
    // A new text (Make one): as if typed.
    void SetText(const std::string& text) {
        value.clear();
        for (const char c : text) {
            Type(c);
        }
        dirty = true;
    }

    // The selection: left / right along its row (wrapping), up / down to the key above or below
    // whose middle is nearest (wrapping top to bottom).
    void Move(Page::Dir d) {
        const auto& keys = layout.keys;
        if (keys.empty()) {
            return;
        }
        const Key& at = keys[static_cast<size_t>(focus)];
        int next = focus;
        if (d == Page::Dir::Left || d == Page::Dir::Right) {
            std::vector<int> row;
            for (int i = 0; i < static_cast<int>(keys.size()); ++i) {
                if (keys[static_cast<size_t>(i)].row == at.row) {
                    row.push_back(i);
                }
            }
            const int n = static_cast<int>(row.size());
            const int i = static_cast<int>(std::find(row.begin(), row.end(), focus) - row.begin());
            next = row[static_cast<size_t>(((i + (d == Page::Dir::Right ? 1 : -1)) % n + n) % n)];
        } else {
            const int rows = keys.back().row + 1;
            const int r = ((at.row + (d == Page::Dir::Down ? 1 : -1)) % rows + rows) % rows;
            float best = 1e9f;
            for (int i = 0; i < static_cast<int>(keys.size()); ++i) {
                const Key& k = keys[static_cast<size_t>(i)];
                if (k.row != r) {
                    continue;
                }
                // Under the key's own span first (a wide key below many), else the nearest middle.
                const float dist = (at.Cx() >= k.x0 && at.Cx() <= k.x1) ? 0.0f
                                                                         : std::abs(k.Cx() - at.Cx());
                if (dist < best) {
                    best = dist;
                    next = i;
                }
            }
        }
        if (next != focus) {
            focus = next;
            dirty = true;
        }
    }

    // A (or X) on the selected key.
    Result Press() {
        return PressKey(focus);
    }
    // The pointer's trigger on a key.
    Result Click(int key) {
        if (key < 0 || key >= static_cast<int>(layout.keys.size())) {
            return Result::None;
        }
        if (focus != key) {
            focus = key;
            dirty = true;
        }
        return PressKey(key);
    }
    // B: the last character off; with nothing typed, the box closes unchanged.
    Result Back() {
        return Delete() ? Result::None : Result::Cancel;
    }

    void SetHover(int key) {
        if (key != hover) {
            hover = key;
            dirty = true;
        }
    }
    // The key at stage (x, y), or -1.
    int HitTest(float x, float y) const {
        for (int i = 0; i < static_cast<int>(layout.keys.size()); ++i) {
            const Key& k = layout.keys[static_cast<size_t>(i)];
            if (x >= k.x0 - 0.5f * layout.gap && x < k.x1 + 0.5f * layout.gap &&
                y >= k.y0 - 0.5f * (RowPitch - KeyH) && y < k.y1 + 0.5f * (RowPitch - KeyH)) {
                return i;
            }
        }
        return -1;
    }

    int IndexOf(KeyKind kind) const {
        for (int i = 0; i < static_cast<int>(layout.keys.size()); ++i) {
            if (layout.keys[static_cast<size_t>(i)].kind == kind) {
                return i;
            }
        }
        return 0;
    }

private:
    Result PressKey(int key) {
        const Key& k = layout.keys[static_cast<size_t>(key)];
        switch (k.kind) {
        case KeyKind::Char:
        case KeyKind::Space:
            Type(k.ch);
            // The glyph's last letter: Done is next.
            if (purpose == Purpose::Glyph && static_cast<int>(value.size()) >= limit) {
                focus = IndexOf(KeyKind::Done);
                dirty = true;
            }
            return Result::None;
        case KeyKind::Delete:
            Delete();
            return Result::None;
        case KeyKind::Make:
            return Result::Make;
        case KeyKind::Cancel:
            return Result::Cancel;
        case KeyKind::Done:
            return Result::Done;
        }
        return Result::None;
    }

    Purpose purpose{Purpose::Glyph};
    Layout layout{MakeLayout(Purpose::Glyph)};
    std::string value;
    int limit{GlyphLength};
    int focus{0};
    int hover{-1};
    bool dirty{true};
};

// What the render draws.
struct View {
    Purpose purpose{Purpose::Glyph};
    std::string title;
    std::string text;
    int limit{GlyphLength};
    std::vector<Key> keys;
    int focus{0};
    int hover{-1};
    std::string help;
    std::vector<Page::KeyItem> guide;
    Page::Glyphs glyphs{};
    bool operator==(const View& o) const {
        return purpose == o.purpose && title == o.title && text == o.text && limit == o.limit &&
               keys.size() == o.keys.size() && focus == o.focus && hover == o.hover &&
               help == o.help && glyphs == o.glyphs;
    }
};

inline View MakeView(const Model& m, const Page::Glyphs& glyphs, std::string notice = {}) {
    View v;
    v.purpose = m.GetPurpose();
    v.title = v.purpose == Purpose::Glyph ? "Chalice Glyph" : "Co-op password";
    v.text = m.Text();
    v.limit = m.Limit();
    v.keys = m.Keys();
    v.focus = m.Focus();
    v.hover = m.Hover();
    v.help = !notice.empty() ? std::move(notice)
             : v.purpose == Purpose::Glyph
                 ? "Type the eight characters of a Chalice Glyph, then Done."
                 : "Friends who type the same password play together.";
    v.glyphs = glyphs;
    v.guide = {{Page::KeyGlyph::DpadUD, "Select"},
               {Page::KeyGlyph::Confirm, "Type"},
               {Page::KeyGlyph::Back, "Delete"}};
    return v;
}

// Draws the keyboard and its glow layer (both PageWidth x PageHeight). False without assets.
bool Render(const Page::Assets& assets, const View& view, Page::Image& page, Page::Image& glow);

} // namespace VR::Keyboard
