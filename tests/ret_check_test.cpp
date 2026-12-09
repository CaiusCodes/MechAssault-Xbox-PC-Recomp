// The return address check (cpu/x86_ops.h X86_CALL_IN, X86_CALL_OUT, X86_RET_CHECK): functions written the way the
// recompiler emits them, on a made-up guest stack. A ret whose return address was overwritten is caught; the CRT's
// own moves of a return address (_chkstk, _SEH_prolog), calls nested past the stack's capacity and a catch that
// resumes after frames were unwound raise no false alarm.
// clang++ -std=c++20 -O1 -Isdk/runtime tests/ret_check_test.cpp -o ret_check_test.exe
#include <cstdio>
#include <cstring>
#include <vector>

#include "cpu/x86_ops.h"

static int g_bad = 0;
static uint32_t g_bad_va = 0;
void x86_bad_return(X86Context&, uint32_t va) {
    g_bad++;
    g_bad_va = va;
}

static int g_failures = 0;
#define CHECK(c)                                               \
    do {                                                       \
        if (!(c)) {                                            \
            std::printf("FAILED line %d: %s\n", __LINE__, #c); \
            g_failures++;                                      \
        }                                                      \
    } while (0)

// a leaf that returns as compiled
static void Leaf(X86Context& ctx, uint8_t* base) {
    X86_RET_CHECK(0x1000u);
    ctx.esp += 4;
}

// a leaf whose local buffer runs over its return address (a stack buffer overrun)
static void Overrun(X86Context& ctx, uint8_t* base) {
    ctx.esp -= 16;  // its locals
    for (uint32_t i = 0; i < 20; i += 4) X86_MEM32(ctx.esp + i) = 0x41414141u;
    ctx.esp += 16;
    X86_RET_CHECK(0x2000u);
    ctx.esp += 4;
}

// _chkstk: moves its return address below the space it makes, then returns from there
static void ChkStk(X86Context& ctx, uint8_t* base) {
    uint32_t ret = X86_MEM32(ctx.esp), size = ctx.eax;
    ctx.esp = ctx.esp + 4 - size;
    ctx.esp -= 4;
    X86_MEM32(ctx.esp) = ret;
    X86_RET_CHECK(0x3000u);
    ctx.esp += 4;
}

// calls itself n deep (ecx), returning as compiled
static void Recurse(X86Context& ctx, uint8_t* base) {
    if (ctx.ecx) {
        ctx.ecx--;
        X86_PUSH32(0x4005u);
        X86_CALL_IN(0x4005u);
        Recurse(ctx, base);
        X86_CALL_OUT();
    }
    X86_RET_CHECK(0x4010u);
    ctx.esp += 4;
}

// throws to a catch continuation in Catcher's frame, as the CRT's jump there does (x86_icall)
static void Thrower(X86Context& ctx, uint8_t* base) {
    X86_PUSH32(0x5005u);
    X86_CALL_IN(0x5005u);  // a call it never comes back from
    throw X86Resume{0x6020u, ctx.esp};
}

// a function with an SEH frame, as codegen_emit.cpp emits one: the catch puts the depth back
static void Catcher(X86Context& ctx, uint8_t* base) {
    const uint32_t x86_frame = ctx.esp, x86_depth = ctx.ret_depth;
    try {
        ctx.esp -= 32;
        X86_PUSH32(0x6010u);
        X86_CALL_IN(0x6010u);
        Thrower(ctx, base);
        X86_CALL_OUT();
    } catch (const X86Resume& r) {
        if (r.esp >= x86_frame) throw;
        ctx.ret_depth = x86_depth;
        ctx.esp = x86_frame;  // x86_resume would run the continuation, which ends with the frame's ret
    }
    X86_RET_CHECK(0x6030u);
    ctx.esp += 4;
}

static void Call(X86Context& ctx, uint8_t* base, X86Func* f, uint32_t ret) {
    X86_PUSH32(ret);
    X86_CALL_IN(ret);
    f(ctx, base);
    X86_CALL_OUT();
}

int main() {
    std::vector<uint8_t> memory(1 << 20);
    uint8_t* base = memory.data();
    std::vector<uint32_t> stack(8);
    X86Context ctx{};
    ctx.ret_stack = stack.data();
    ctx.ret_cap = uint32_t(stack.size());
    const uint32_t top = 0x80000;
    ctx.esp = top;

    Call(ctx, base, Leaf, 0x111u);
    CHECK(g_bad == 0 && ctx.esp == top && ctx.ret_depth == 0);

    Call(ctx, base, Overrun, 0x222u);
    CHECK(g_bad == 1 && g_bad_va == 0x2000u && ctx.esp == top && ctx.ret_depth == 0);
    g_bad = 0;

    ctx.eax = 0x40;
    Call(ctx, base, ChkStk, 0x333u);
    CHECK(g_bad == 0 && ctx.esp == top - 0x40 && ctx.ret_depth == 0);
    ctx.esp = top;

    // deeper than the 8 kept: those past them are not checked, the rest still are
    ctx.ecx = 20;
    Call(ctx, base, Recurse, 0x444u);
    CHECK(g_bad == 0 && ctx.esp == top && ctx.ret_depth == 0 && ctx.ecx == 0);

    Call(ctx, base, Catcher, 0x555u);
    CHECK(g_bad == 0 && ctx.esp == top && ctx.ret_depth == 0);

    // a context without a stack checks nothing
    X86Context bare{};
    bare.esp = top;
    Call(bare, base, Overrun, 0x777u);
    CHECK(g_bad == 0 && bare.ret_depth == 0);

    std::printf("%s (%d failures)\n", g_failures ? "FAILED" : "ok", g_failures);
    return g_failures ? 1 : 0;
}
