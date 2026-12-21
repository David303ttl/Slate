/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_TEST_NORETURN_BOUNDARY_H
#define SLATE_TEST_NORETURN_BOUNDARY_H

namespace slate::test {
// Returns to the caller when a faked noreturn platform call jumps out. The builtins restore the stack directly:
// the Windows longjmp unwinds through frame records that optimized callers do not keep.
class NoreturnBoundary {
public:
    // True when `call` left through jump().
    template <typename Call>
    [[gnu::noinline]] bool run(Call call) {
        if (__builtin_setjmp(state_) != 0) return true;
        call();
        return false;
    }
    [[noreturn]] void jump() { __builtin_longjmp(state_, 1); }
private:
    void* state_[5];  // Size fixed by the compiler builtin.
};
}
#endif
