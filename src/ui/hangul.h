// SPDX-License-Identifier: GPL-3.0-only
// Turns typed Latin letters into Hangul with the two-set (Dubeolsik) layout,
// on top of libhangul.
#pragma once

#include <string>
#include <vector>

struct _HangulInputContext;

namespace mz {

class HangulComposer {
public:
    struct Result {
        std::string commit;   // text that is final
        std::string preedit;  // the syllable still being composed
    };

    HangulComposer();
    ~HangulComposer();
    HangulComposer(const HangulComposer&)            = delete;
    HangulComposer& operator=(const HangulComposer&) = delete;

    // Any typed ASCII character. One that Hangul has no use for comes back at
    // the end of commit, after the syllable it ended.
    Result feed(char ascii);
    // Removes the last jamo. False when nothing is being composed.
    bool backspace(Result& out);
    // Goes back to the state before the last feed() or backspace().
    void undo();
    // Forgets the syllable being composed; the caller keeps its text.
    void reset();
    bool composing() const;

private:
    // libhangul cannot save its state, so undo() replays what was typed since
    // the context was last empty. A backspace is recorded as '\b'.
    void record(char op);
    void replay(size_t count);

    _HangulInputContext* ic_ = nullptr;
    std::vector<char> ops_;
};

}  // namespace mz
