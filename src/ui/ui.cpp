// SPDX-License-Identifier: GPL-3.0-only
#include "ui/ui.h"

#include <cctype>
#include <cstring>
#include <fstream>
#include <unordered_map>

#include "common/util.h"
#include "ui/fonts/fonts.h"

namespace mz::ui {

namespace {

constexpr size_t kDefaultAccent = 3;  // Green
size_t g_accent                 = kDefaultAccent;
bool g_appearance_loaded        = false;
bool g_imperial                 = false;
Sounds g_sounds                 = Sounds::All;
bool g_korean_keyboard          = false;
bool g_hangul_mode              = false;

std::string appearance_file()
{
    return user_state_dir() + "/appearance";
}

}  // namespace

const std::vector<Accent>& accents()
{
    static const std::vector<Accent> list = {
        {"Red", 0xff7b72},  {"Orange", 0xffa657}, {"Yellow", 0xf2cc60}, {"Green", 0x67ea94},
        {"Teal", 0x56d4dd}, {"Blue", 0x79c0ff},   {"Purple", 0xd2a8ff}, {"Pink", 0xf778ba},
    };
    return list;
}

void load_appearance()
{
    if (g_appearance_loaded) return;
    g_appearance_loaded = true;
    std::ifstream in(appearance_file());
    std::string key, value;
    while (in >> key >> value) {
        if (key == "units") g_imperial = value == "imperial";
        if (key == "sounds") g_sounds = value == "off" ? Sounds::Off : value == "direct" ? Sounds::Direct : Sounds::All;
        if (key == "keyboard") g_korean_keyboard = value == "korean";
        if (key != "accent") continue;
        for (size_t i = 0; i < accents().size(); ++i) {
            if (value == accents()[i].name) g_accent = i;
        }
    }
}

void save_appearance()
{
    make_dirs(user_state_dir());
    std::ofstream out(appearance_file() + ".tmp", std::ios::trunc);
    if (!out) return;
    out << "accent " << accents()[g_accent].name << '\n' << "units " << (g_imperial ? "imperial" : "metric") << '\n'
        << "sounds " << (g_sounds == Sounds::Off ? "off" : g_sounds == Sounds::Direct ? "direct" : "all") << '\n'
        << "keyboard " << (g_korean_keyboard ? "korean" : "english") << '\n';
    out.close();
    rename((appearance_file() + ".tmp").c_str(), appearance_file().c_str());
}

size_t accent_index()
{
    load_appearance();
    return g_accent;
}

void set_accent(size_t index)
{
    if (index >= accents().size()) return;
    load_appearance();
    g_accent = index;
    save_appearance();
}

bool imperial()
{
    load_appearance();
    return g_imperial;
}

void set_imperial(bool on)
{
    load_appearance();
    g_imperial = on;
    save_appearance();
}

Sounds sounds()
{
    load_appearance();
    return g_sounds;
}

void set_sounds(Sounds mode)
{
    load_appearance();
    g_sounds = mode;
    save_appearance();
}

bool korean_keyboard()
{
    load_appearance();
    return g_korean_keyboard;
}

void set_korean_keyboard(bool on)
{
    load_appearance();
    g_korean_keyboard = on;
    if (!on) g_hangul_mode = false;
    save_appearance();
}

bool hangul_mode()
{
    return g_hangul_mode;
}

void toggle_hangul_mode()
{
    if (korean_keyboard()) g_hangul_mode = !g_hangul_mode;
}

const char* sounds_name(Sounds mode)
{
    switch (mode) {
        case Sounds::Off:
            return "Off";
        case Sounds::Direct:
            return "Direct messages";
        default:
            return "All messages";
    }
}

lv_color_t c_bg()
{
    return lv_color_hex(0x0b0f14);
}
lv_color_t c_bar()
{
    return lv_color_hex(0x18212b);
}
lv_color_t c_text()
{
    return lv_color_hex(0xe6edf3);
}
lv_color_t c_dim()
{
    return lv_color_hex(0x8b98a5);
}
lv_color_t c_accent()
{
    return lv_color_hex(accents()[accent_index()].rgb);
}
lv_color_t c_select()
{
    return lv_color_hex(0x1f3a5a);
}
lv_color_t c_warn()
{
    return lv_color_hex(0xf0b429);
}
lv_color_t c_error()
{
    return lv_color_hex(0xff6b6b);
}
lv_color_t c_me()
{
    return lv_color_hex(0x6cb6ff);
}

lv_color_t node_color(uint32_t num)
{
    static const uint32_t palette[] = {0xffa657, 0x7ee787, 0xd2a8ff, 0x79c0ff, 0xf778ba,
                                       0xe3b341, 0x56d4dd, 0xffa198, 0xa5d6ff, 0xb4f1b4};
    const uint32_t h = (num ^ (num >> 11) ^ (num >> 21)) * 2654435761u;
    return lv_color_hex(palette[(h >> 8) % (sizeof(palette) / sizeof(palette[0]))]);
}

const lv_font_t* font()
{
    return mz_font_main();
}

const lv_font_t* font_small()
{
    return mz_font_small();
}

lv_obj_t* box(lv_obj_t* parent)
{
    lv_obj_t* o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
    return o;
}

lv_obj_t* label(lv_obj_t* parent, const std::string& text, lv_color_t color, const lv_font_t* f)
{
    lv_obj_t* l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, f ? f : font(), 0);
    lv_obj_set_style_text_color(l, color, 0);
    lv_label_set_text(l, text.c_str());
    return l;
}

void set_text(lv_obj_t* l, const std::string& text)
{
    const char* current = lv_label_get_text(l);
    if (current && text == current) return;
    lv_label_set_text(l, text.c_str());
}

void set_bg(lv_obj_t* obj, lv_color_t color)
{
    lv_obj_set_style_bg_color(obj, color, 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
}

// ------------------------------------------------------------ scroll hints

namespace {

// Tell the two arrows apart from the area's other children.
char g_hint_up, g_hint_down;

void on_scrolled(lv_event_t* e)
{
    update_scroll_hints(static_cast<lv_obj_t*>(lv_event_get_target(e)));
}

lv_obj_t* make_hint(lv_obj_t* parent, const char* symbol, void* tag, lv_align_t where, int dy)
{
    lv_obj_t* l = label(parent, symbol, c_accent(), font_small());
    lv_obj_set_user_data(l, tag);
    // Stays put while the rest scrolls, and does not count as content.
    lv_obj_add_flag(l, LV_OBJ_FLAG_FLOATING);
    lv_obj_add_flag(l, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_style_pad_hor(l, 3, 0);
    lv_obj_set_style_radius(l, 6, 0);
    set_bg(l, c_bar());
    lv_obj_align(l, where, 0, dy);
    return l;
}

}  // namespace

void add_scroll_hints(lv_obj_t* obj)
{
    bool watched = false;
    for (uint32_t i = 0; i < lv_obj_get_event_count(obj); ++i) {
        watched = watched || lv_event_dsc_get_cb(lv_obj_get_event_dsc(obj, i)) == on_scrolled;
    }
    if (!watched) lv_obj_add_event_cb(obj, on_scrolled, LV_EVENT_SCROLL, nullptr);
    make_hint(obj, LV_SYMBOL_UP, &g_hint_up, LV_ALIGN_TOP_MID, 0);
    make_hint(obj, LV_SYMBOL_DOWN, &g_hint_down, LV_ALIGN_BOTTOM_MID, 0);
    update_scroll_hints(obj);
}

void update_scroll_hints(lv_obj_t* obj)
{
    lv_obj_update_layout(obj);
    lv_obj_t* up   = nullptr;
    lv_obj_t* down = nullptr;
    for (uint32_t i = 0; i < lv_obj_get_child_count(obj); ++i) {
        lv_obj_t* child = lv_obj_get_child(obj, static_cast<int32_t>(i));
        if (lv_obj_get_user_data(child) == &g_hint_up) up = child;
        if (lv_obj_get_user_data(child) == &g_hint_down) down = child;
    }
    const auto show = [](lv_obj_t* hint, bool on) {
        if (!hint) return;
        if (on == lv_obj_has_flag(hint, LV_OBJ_FLAG_HIDDEN)) {
            if (on) {
                lv_obj_remove_flag(hint, LV_OBJ_FLAG_HIDDEN);
            } else {
                lv_obj_add_flag(hint, LV_OBJ_FLAG_HIDDEN);
            }
        }
        if (on) {
            lv_obj_set_style_text_color(hint, c_accent(), 0);
            lv_obj_move_foreground(hint);
        }
    };
    show(up, lv_obj_get_scroll_top(obj) > 2);
    show(down, lv_obj_get_scroll_bottom(obj) > 2);
}

// ------------------------------------------------------------- text cleanup

namespace {

struct Replacement {
    uint32_t cp;
    const char* text;
};
constexpr Replacement kReplacements[] = {
    {0x2018, "'"},     {0x2019, "'"},     {0x201C, "\""},   {0x201D, "\""},     {0x2013, "-"},      {0x2014, "-"},
    {0x2026, "..."},   {0x00A0, " "},     {0x2764, "<3"},   {0x1F44D, "+1"},    {0x1F44E, "-1"},    {0x1F602, ":'D"},
    {0x1F923, ":'D"},  {0x1F600, ":D"},   {0x1F603, ":D"},  {0x1F604, ":D"},    {0x1F601, ":D"},    {0x1F642, ":)"},
    {0x1F60A, ":)"},   {0x1F609, ";)"},   {0x1F622, ":'("}, {0x1F62D, ":'("},   {0x1F641, ":("},    {0x1F61E, ":("},
    {0x1F621, ">:("},  {0x1F62E, ":o"},   {0x1F914, ":?"},  {0x1F44B, "o/"},    {0x1F64F, "_/\\_"}, {0x1F389, "\\o/"},
    {0x1F525, "(fire)"}, {0x2705, "[v]"}, {0x274C, "[x]"},  {0x2753, "?"},      {0x2757, "!"},      {0x1F4E1, "(ant)"},
    {0x1F4CD, "(pin)"}, {0x1F50B, "(bat)"}, {0x26A1, "(zap)"}, {0x1F680, "(rocket)"}, {0x1F440, "(eyes)"}, {0x1F4AF, "100"},
    {0x1F60D, "<3"},   {0x1F970, "<3"},   {0x1F499, "<3"},  {0x1F49A, "<3"},    {0x1F60E, "B)"},    {0x1F31E, "(sun)"},
    {0x2600, "(sun)"}, {0x1F327, "(rain)"}, {0x2744, "(snow)"}, {0x1F37B, "(beer)"}, {0x1F37A, "(beer)"}, {0x2615, "(coffee)"},
};

// Asking the TrueType fallbacks for a glyph they lack is slow and noisy, so
// each code point is looked up once.
bool font_has(uint32_t cp)
{
    // The Hangul font has every syllable or is missing, and there are more
    // syllables than the table below holds, so one of them answers for all.
    if (cp >= 0xAC00 && cp <= 0xD7A3) cp = 0xAC00;
    static std::unordered_map<uint32_t, bool> known;
    const auto it = known.find(cp);
    if (it != known.end()) return it->second;
    lv_font_glyph_dsc_t dsc;
    const bool has = lv_font_get_glyph_dsc(font(), &dsc, cp, 0) && !dsc.is_placeholder;
    if (known.size() < 4096) known[cp] = has;
    return has;
}

void append_utf8(std::string& out, uint32_t cp)
{
    if (cp < 0x80) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

}  // namespace

std::string clean(const std::string& text, bool single_line)
{
    std::string out;
    out.reserve(text.size());
    const auto* s = reinterpret_cast<const uint8_t*>(text.data());
    const size_t n = text.size();
    for (size_t i = 0; i < n;) {
        uint32_t cp = s[i];
        size_t len  = 1;
        if (cp >= 0xF0 && i + 3 < n) {
            cp  = ((cp & 0x07) << 18) | ((s[i + 1] & 0x3F) << 12) | ((s[i + 2] & 0x3F) << 6) | (s[i + 3] & 0x3F);
            len = 4;
        } else if (cp >= 0xE0 && i + 2 < n) {
            cp  = ((cp & 0x0F) << 12) | ((s[i + 1] & 0x3F) << 6) | (s[i + 2] & 0x3F);
            len = 3;
        } else if (cp >= 0xC0 && i + 1 < n) {
            cp  = ((cp & 0x1F) << 6) | (s[i + 1] & 0x3F);
            len = 2;
        } else if (cp >= 0x80) {
            cp = '?';
        }
        i += len;

        if (cp == '\n' || cp == '\r' || cp == '\t') {
            if (cp == '\r') continue;
            out.push_back(single_line || cp == '\t' ? ' ' : '\n');
            continue;
        }
        if (cp < 0x20) continue;
        // Invisible modifiers that only make sense next to a colour emoji.
        if (cp == 0xFE0F || cp == 0xFE0E || cp == 0x200D || cp == 0x200B || (cp >= 0x1F3FB && cp <= 0x1F3FF)) continue;
        if (cp < 0x7F || font_has(cp)) {
            append_utf8(out, cp);
            continue;
        }
        const char* replacement = nullptr;
        for (const auto& r : kReplacements) {
            if (r.cp == cp) {
                replacement = r.text;
                break;
            }
        }
        out += replacement ? replacement : (cp >= 0x1F000 || (cp >= 0x2600 && cp <= 0x27BF) ? "(*)" : "?");
    }
    return out;
}

// ------------------------------------------------------------------- list

ListView::ListView(lv_obj_t* parent, int x, int y, int w, int h) : w_(w), h_(h)
{
    cont_ = lv_obj_create(parent);
    lv_obj_remove_style_all(cont_);
    lv_obj_set_pos(cont_, x, y);
    lv_obj_set_size(cont_, w, h);
    lv_obj_set_scroll_dir(cont_, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(cont_, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_style_bg_color(cont_, c_dim(), LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(cont_, LV_OPA_70, LV_PART_SCROLLBAR);
    lv_obj_set_style_width(cont_, 2, LV_PART_SCROLLBAR);
    lv_obj_remove_flag(cont_, LV_OBJ_FLAG_CLICKABLE);
}

void ListView::set_height(int h)
{
    if (h == h_) return;
    h_ = h;
    lv_obj_set_height(cont_, h);
    if (!rows_.empty()) select(selected_);
}

bool ListView::selectable(int index) const
{
    return index >= 0 && index < static_cast<int>(items_.size()) && !items_[static_cast<size_t>(index)].header;
}

void ListView::rebuild()
{
    lv_obj_clean(cont_);
    rows_.clear();
    rows_.resize(items_.size());
    for (size_t i = 0; i < items_.size(); ++i) {
        Row& r = rows_[i];
        r.row  = box(cont_);
        lv_obj_set_pos(r.row, 0, static_cast<int>(i) * kRowH);
        lv_obj_set_size(r.row, w_, kRowH);
        int x = 4;
        if (prefix_w_ > 0) {
            r.prefix = label(r.row, "", c_text());
            lv_obj_set_pos(r.prefix, x, 1);
            lv_obj_set_width(r.prefix, prefix_w_);
            lv_label_set_long_mode(r.prefix, LV_LABEL_LONG_CLIP);
            x += prefix_w_ + 4;
        }
        r.text = label(r.row, "", c_text());
        lv_obj_set_pos(r.text, x, 1);
        lv_label_set_long_mode(r.text, LV_LABEL_LONG_DOT);
        lv_obj_set_height(r.text, kRowH - 1);
        r.right = label(r.row, "", c_dim());
        lv_obj_align(r.right, LV_ALIGN_TOP_RIGHT, -5, 1);
    }
    add_scroll_hints(cont_);
}

void ListView::apply(size_t i)
{
    const ListItem& it = items_[i];
    Row& r             = rows_[i];
    const bool sel     = static_cast<int>(i) == selected_ && !it.header;
    if (sel) {
        set_bg(r.row, c_select());
    } else if (it.header) {
        set_bg(r.row, c_bar());
    } else {
        lv_obj_set_style_bg_opa(r.row, LV_OPA_TRANSP, 0);
    }
    if (r.prefix) {
        set_text(r.prefix, it.prefix);
        lv_obj_set_style_text_color(r.prefix, it.has_prefix_color ? it.prefix_color : c_text(), 0);
    }
    set_text(r.text, it.text);
    lv_obj_set_style_text_color(r.text, it.header ? c_accent() : (it.has_color ? it.color : c_text()), 0);
    lv_obj_set_style_text_font(r.text, font(), 0);
    set_text(r.right, it.right);
    lv_obj_set_style_text_color(r.right, it.has_right_color ? it.right_color : c_dim(), 0);
    // Leave room for the right-hand cell so the two never overlap.
    lv_obj_update_layout(r.right);
    const int right_w = it.right.empty() ? 0 : lv_obj_get_width(r.right) + 8;
    const int x       = lv_obj_get_x(r.text);
    lv_obj_set_width(r.text, w_ - x - right_w - 6);
    lv_obj_align(r.right, LV_ALIGN_TOP_RIGHT, -5, 1);
}

void ListView::set_items(const std::vector<ListItem>& items)
{
    const bool resize = items.size() != items_.size();
    // Rows that come and go above the highlighted one would move the
    // highlight onto another row: it follows the row it was on instead.
    if (resize && selected_ >= 0 && selected_ < static_cast<int>(items_.size())) {
        const ListItem& was = items_[static_cast<size_t>(selected_)];
        for (size_t i = 0; i < items.size(); ++i) {
            if (items[i].text == was.text && items[i].prefix == was.prefix) {
                selected_ = static_cast<int>(i);
                break;
            }
        }
    }
    items_ = items;
    if (resize) rebuild();
    if (selected_ >= static_cast<int>(items_.size())) selected_ = static_cast<int>(items_.size()) - 1;
    if (selected_ < 0) selected_ = 0;
    if (!selectable(selected_)) {
        for (int i = 0; i < static_cast<int>(items_.size()); ++i) {
            if (selectable(i)) {
                selected_ = i;
                break;
            }
        }
    }
    for (size_t i = 0; i < items_.size(); ++i) apply(i);
    if (resize) select(selected_);
    update_scroll_hints(cont_);
}

void ListView::select(int index)
{
    if (items_.empty()) {
        selected_ = 0;
        return;
    }
    if (index < 0) index = 0;
    if (index >= static_cast<int>(items_.size())) index = static_cast<int>(items_.size()) - 1;
    const int previous = selected_;
    selected_          = index;
    if (previous >= 0 && previous < static_cast<int>(rows_.size())) apply(static_cast<size_t>(previous));
    apply(static_cast<size_t>(selected_));
    // Keep a section header visible when its first entry is selected.
    const int top = selected_ > 0 && items_[static_cast<size_t>(selected_ - 1)].header ? selected_ - 1 : selected_;
    lv_obj_scroll_to_view(rows_[static_cast<size_t>(top)].row, LV_ANIM_OFF);
    lv_obj_scroll_to_view(rows_[static_cast<size_t>(selected_)].row, LV_ANIM_OFF);
    update_scroll_hints(cont_);
}

void ListView::move(int delta)
{
    if (items_.empty()) return;
    const int step = delta > 0 ? 1 : -1;
    int target     = selected_;
    int remaining  = delta > 0 ? delta : -delta;
    int probe      = selected_;
    while (remaining > 0) {
        probe += step;
        if (probe < 0 || probe >= static_cast<int>(items_.size())) break;
        if (selectable(probe)) {
            target = probe;
            --remaining;
        }
    }
    if (target != selected_) {
        select(target);
    } else if (step < 0) {
        lv_obj_scroll_to_y(cont_, 0, LV_ANIM_OFF);
    }
}

bool ListView::handle_key(const Key& key)
{
    const int page = h_ / kRowH - 1;
    switch (key.k) {
        case K::Up:
            move(-1);
            return true;
        case K::Down:
            move(1);
            return true;
        case K::PageUp:
            move(-page);
            return true;
        case K::PageDown:
            move(page);
            return true;
        case K::Home:
            move(-100000);
            return true;
        case K::End:
            move(100000);
            return true;
        default:
            return false;
    }
}

// ------------------------------------------------------------- text field

TextField::TextField(lv_obj_t* parent, int x, int y, int w, const std::string& placeholder)
{
    ta_ = lv_textarea_create(parent);
    lv_obj_remove_style_all(ta_);
    lv_obj_set_pos(ta_, x, y);
    lv_obj_set_size(ta_, w, kRowH + 1);
    lv_textarea_set_one_line(ta_, true);
    lv_textarea_set_placeholder_text(ta_, placeholder.c_str());
    lv_obj_set_style_text_font(ta_, font(), 0);
    lv_obj_set_style_text_color(ta_, c_text(), 0);
    lv_obj_set_style_text_color(ta_, c_dim(), LV_PART_TEXTAREA_PLACEHOLDER);
    lv_obj_set_style_pad_left(ta_, 4, 0);
    lv_obj_set_style_pad_right(ta_, 4, 0);
    lv_obj_set_style_pad_top(ta_, 1, 0);
    set_bg(ta_, c_bar());
    // A steady block cursor: the default one blinks through an animation timer.
    lv_obj_set_style_bg_color(ta_, c_accent(), LV_PART_CURSOR | LV_STATE_FOCUSED);
    lv_obj_set_style_bg_opa(ta_, LV_OPA_COVER, LV_PART_CURSOR | LV_STATE_FOCUSED);
    lv_obj_set_style_width(ta_, 2, LV_PART_CURSOR | LV_STATE_FOCUSED);
    lv_obj_set_style_anim_duration(ta_, 0, LV_PART_CURSOR | LV_STATE_FOCUSED);
    lv_obj_add_state(ta_, LV_STATE_FOCUSED);
    lv_obj_remove_flag(ta_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_scrollbar_mode(ta_, LV_SCROLLBAR_MODE_OFF);
    lv_obj_t* shown = lv_textarea_get_label(ta_);
    lv_obj_set_style_bg_color(shown, c_select(), LV_PART_SELECTED);
    lv_obj_set_style_bg_opa(shown, LV_OPA_COVER, LV_PART_SELECTED);
    lv_obj_set_style_text_color(shown, c_text(), LV_PART_SELECTED);
    refresh_tag();
}

void TextField::set_accept(const char* chars)
{
    lv_textarea_set_accepted_chars(ta_, chars);
    has_accept_ = true;
    end_composition();
    refresh_tag();
}

// The label at the right edge. Without Korean typing it is not there at all.
void TextField::refresh_tag()
{
    if (!korean_keyboard() || has_accept_) {
        if (tag_) {
            lv_obj_delete(tag_);
            tag_ = nullptr;
            lv_obj_set_style_pad_right(ta_, 4, 0);
        }
        return;
    }
    const bool korean = hangul_mode();
    if (!tag_) {
        tag_ = label(ta_, "", c_dim());
        lv_obj_add_flag(tag_, LV_OBJ_FLAG_FLOATING);
        lv_obj_align(tag_, LV_ALIGN_RIGHT_MID, -4, 0);
        lv_obj_set_style_pad_right(ta_, 4 + 22, 0);
    }
    mz::ui::set_text(tag_, korean ? "\xED\x95\x9C" : "EN");  // 한
    lv_obj_set_style_text_color(tag_, korean ? c_accent() : c_dim(), 0);
    lv_obj_align(tag_, LV_ALIGN_RIGHT_MID, -4, 0);
}

void TextField::show_preedit()
{
    lv_obj_t* shown = lv_textarea_get_label(ta_);
    if (preedit_chars_ == 0) {
        lv_label_set_text_selection_start(shown, LV_DRAW_LABEL_NO_TXT_SEL);
        lv_label_set_text_selection_end(shown, LV_DRAW_LABEL_NO_TXT_SEL);
        return;
    }
    const uint32_t cursor = lv_textarea_get_cursor_pos(ta_);
    lv_label_set_text_selection_start(shown, cursor - static_cast<uint32_t>(preedit_chars_));
    lv_label_set_text_selection_end(shown, cursor);
}

// The syllable stays as text; it only stops being replaced.
void TextField::end_composition()
{
    if (!composer_.composing() && preedit_chars_ == 0) return;
    composer_.reset();
    preedit_chars_ = 0;
    preedit_bytes_ = 0;
    show_preedit();
}

void TextField::apply(const HangulComposer::Result& r)
{
    const size_t now = strlen(lv_textarea_get_text(ta_));
    if (now - preedit_bytes_ + r.commit.size() + r.preedit.size() > max_bytes_) {
        // Would not fit: keep what is there, and the composer as it was.
        composer_.undo();
        return;
    }
    for (size_t i = 0; i < preedit_chars_; ++i) lv_textarea_delete_char(ta_);
    const std::string add = r.commit + r.preedit;
    if (!add.empty()) lv_textarea_add_text(ta_, add.c_str());
    preedit_chars_ = 0;
    for (const char c : r.preedit) {
        if ((static_cast<unsigned char>(c) & 0xC0) != 0x80) ++preedit_chars_;
    }
    preedit_bytes_ = r.preedit.size();
    // Adding text clears the highlight, so it is set last.
    show_preedit();
}

// True when the key is one that Korean typing takes.
bool TextField::compose(const Key& key)
{
    if (key.k == K::Char) {
        if (key.ctrl || key.ch >= 0x80 || !hangul_mode() || has_accept_) return false;
        // Only Shift picks the doubled letters (R is ㄲ, not ㄱ): Caps Lock
        // is no part of Korean typing.
        char c = static_cast<char>(key.ch);
        if (key.caps && isalpha(static_cast<unsigned char>(c))) c = static_cast<char>(c ^ 0x20);
        apply(composer_.feed(c));
        return true;
    }
    if (key.k == K::Backspace && composer_.composing()) {
        HangulComposer::Result r;
        if (composer_.backspace(r)) apply(r);
        return true;
    }
    return false;
}

std::string TextField::text() const
{
    return lv_textarea_get_text(ta_);
}

void TextField::set_text(const std::string& text)
{
    end_composition();
    lv_textarea_set_text(ta_, text.c_str());
    lv_textarea_set_cursor_pos(ta_, LV_TEXTAREA_CURSOR_LAST);
}

bool TextField::insert(const std::string& text)
{
    end_composition();
    if (strlen(lv_textarea_get_text(ta_)) + text.size() > max_bytes_) return false;
    lv_textarea_add_text(ta_, text.c_str());
    return true;
}

bool TextField::handle_key(const Key& key)
{
    const bool toggle = key.k == K::Lang || (key.k == K::Char && key.ctrl && key.ch == ' ');
    if (toggle && korean_keyboard()) {
        end_composition();
        toggle_hangul_mode();
        refresh_tag();
        return true;
    }
    refresh_tag();
    if (compose(key)) return true;
    // Any other key ends the syllable, and is handled as usual.
    end_composition();
    switch (key.k) {
        case K::Char: {
            if (key.ctrl) return false;
            if (strlen(lv_textarea_get_text(ta_)) >= max_bytes_) return true;
            char buf[5] = {};
            if (key.ch < 0x80) {
                buf[0] = static_cast<char>(key.ch);
            } else {
                return true;
            }
            lv_textarea_add_text(ta_, buf);
            return true;
        }
        case K::Backspace:
            lv_textarea_delete_char(ta_);
            return true;
        case K::Delete:
            lv_textarea_delete_char_forward(ta_);
            return true;
        case K::Left:
            lv_textarea_cursor_left(ta_);
            return true;
        case K::Right:
            lv_textarea_cursor_right(ta_);
            return true;
        case K::Home:
            lv_textarea_set_cursor_pos(ta_, 0);
            return true;
        case K::End:
            lv_textarea_set_cursor_pos(ta_, LV_TEXTAREA_CURSOR_LAST);
            return true;
        default:
            return false;
    }
}

}  // namespace mz::ui
