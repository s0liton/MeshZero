// SPDX-License-Identifier: GPL-3.0-only
#include <cstdio>
#include <string>

#include "ui/hangul.h"

using namespace mz;

static int failures = 0;

#define CHECK(cond)                                                     \
    do {                                                                \
        if (!(cond)) {                                                  \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                 \
        }                                                               \
    } while (0)

// Types the letters and returns everything committed, then the syllable still
// being composed after a "|".
static std::string type(HangulComposer& c, const std::string& keys)
{
    std::string done, pending;
    for (const char k : keys) {
        const auto r = c.feed(k);
        done += r.commit;
        pending = r.preedit;
    }
    return done + "|" + pending;
}

static void test_sentence()
{
    HangulComposer c;
    CHECK(type(c, "dkssudgktpdy") == "\xEC\x95\x88\xEB\x85\x95\xED\x95\x98\xEC\x84\xB8|\xEC\x9A\x94");  // 안녕하세|요
    CHECK(c.composing());
}

static void test_final_consonant_moves()
{
    HangulComposer c;
    c.feed('r');
    c.feed('k');
    const auto r = c.feed('s');
    CHECK(r.commit.empty() && r.preedit == "\xEA\xB0\x84");  // 간
    const auto n = c.feed('k');
    CHECK(n.commit == "\xEA\xB0\x80" && n.preedit == "\xEB\x82\x98");  // 가, 나
}

static void test_backspace()
{
    HangulComposer c;
    type(c, "rks");  // 간
    HangulComposer::Result r;
    CHECK(c.backspace(r) && r.preedit == "\xEA\xB0\x80");  // 가
    CHECK(c.backspace(r) && r.preedit == "\xE3\x84\xB1");  // ㄱ
    CHECK(c.backspace(r) && r.preedit.empty());
    CHECK(!c.composing());
    CHECK(!c.backspace(r));
}

static void test_other_keys()
{
    HangulComposer c;
    CHECK(c.feed('Q').preedit == "\xE3\x85\x83");  // ㅃ
    c.reset();
    CHECK(!c.composing());
    CHECK(type(c, "rk1") == "\xEA\xB0\x80" "1|");  // 가1
    CHECK(type(c, "rk ") == "\xEA\xB0\x80 |");     // "가 "
    CHECK(!c.composing());
}

static void test_undo()
{
    HangulComposer c;
    type(c, "rks");  // 간
    c.feed('k');     // 가 and 나
    c.undo();
    CHECK(c.composing());
    auto r = c.feed('k');  // the same again: nothing was lost
    CHECK(r.commit == "\xEA\xB0\x80" && r.preedit == "\xEB\x82\x98");
    c.undo();
    HangulComposer::Result b;
    CHECK(c.backspace(b) && b.preedit == "\xEA\xB0\x80");  // back to 가

    // After a backspace.
    HangulComposer d;
    type(d, "rks");
    d.backspace(b);  // 가
    d.undo();        // 간 again
    r = d.feed('k');
    CHECK(r.commit == "\xEA\xB0\x80" && r.preedit == "\xEB\x82\x98");

    // After a key that ended the syllable.
    HangulComposer e;
    type(e, "rk");
    e.feed(' ');
    e.undo();
    CHECK(e.composing());
    CHECK(e.feed('s').preedit == "\xEA\xB0\x84");

    // Nothing to undo.
    HangulComposer f;
    f.undo();
    CHECK(!f.composing());
}

int main()
{
    test_sentence();
    test_final_consonant_moves();
    test_backspace();
    test_other_keys();
    test_undo();
    if (failures == 0) printf("all tests passed\n");
    return failures == 0 ? 0 : 1;
}
