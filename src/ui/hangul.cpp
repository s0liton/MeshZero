// SPDX-License-Identifier: GPL-3.0-only
#include "ui/hangul.h"

#include <cstdint>

#include <hangul.h>

namespace mz {
namespace {

void append_utf8(std::string& out, uint32_t cp)
{
    if (cp < 0x80) {
        out += static_cast<char>(cp);
    } else if (cp < 0x800) {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

std::string utf8(const ucschar* s)
{
    std::string out;
    for (; s && *s; ++s) append_utf8(out, *s);
    return out;
}

}  // namespace

HangulComposer::HangulComposer() : ic_(hangul_ic_new("2")) {}

HangulComposer::~HangulComposer()
{
    hangul_ic_delete(ic_);
}

HangulComposer::Result HangulComposer::feed(char ascii)
{
    record(ascii);
    Result r;
    const bool used = hangul_ic_process(ic_, static_cast<unsigned char>(ascii));
    r.commit        = utf8(hangul_ic_get_commit_string(ic_));
    r.preedit       = utf8(hangul_ic_get_preedit_string(ic_));
    if (!used) r.commit += ascii;
    return r;
}

bool HangulComposer::backspace(Result& out)
{
    out = Result{};
    if (!composing()) return false;
    record('\b');
    hangul_ic_backspace(ic_);
    out.preedit = utf8(hangul_ic_get_preedit_string(ic_));
    return true;
}

void HangulComposer::undo()
{
    if (ops_.empty()) return;
    replay(ops_.size() - 1);
}

void HangulComposer::reset()
{
    hangul_ic_reset(ic_);
    ops_.clear();
}

bool HangulComposer::composing() const
{
    return !hangul_ic_is_empty(ic_);
}

void HangulComposer::record(char op)
{
    // From an empty context nothing earlier matters.
    if (!composing()) ops_.clear();
    ops_.push_back(op);
}

void HangulComposer::replay(size_t count)
{
    hangul_ic_reset(ic_);
    const std::vector<char> ops(ops_.begin(), ops_.begin() + static_cast<long>(count));
    for (const char op : ops) {
        if (op == '\b') {
            hangul_ic_backspace(ic_);
        } else {
            hangul_ic_process(ic_, static_cast<unsigned char>(op));
        }
    }
    ops_ = ops;
}

}  // namespace mz
