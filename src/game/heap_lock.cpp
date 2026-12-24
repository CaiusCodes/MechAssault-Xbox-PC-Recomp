// The game's own allocator (Rev 1 0x1F810, 2002 0x1E890) and its two frees go to the process heap with
// HEAP_NO_SERIALIZE, under a lock of the game's own. The C runtime's malloc, calloc and free use the same heap under the
// heap's lock, not the game's, so a thread of each kind can be in the heap's free lists at once. On the Xbox's one
// processor that takes a thread switch at the wrong instruction; here the threads run at the same time, and the lists
// broke: a crash in 0x1B3CC (allocate, by the title screen's load) and 0x1A036 (join free blocks, by the thread that
// copies Common.mgf to the utility drive) at once, on a first start with the intro skipped, so nothing kept the two
// apart (Steam Deck, 2026-12-24). A first start under Proton had crashed in 0x1A036 as well (2026-12-04).
//
// The flag is taken off at the three calls, so every user of the heap takes its lock. The lock can be taken again by
// the thread that has it, and the heap calls nothing of the game's while it holds it, so nothing can wait in a circle.
#include "cpu/x86_context.h"

#include "kernel/kernel.h"

// at the call: the heap at [esp], the flags at [esp+4]
void MechAssaultHeapLock(X86Context& ctx, uint8_t*) { kernel::W32(ctx.esp + 4, kernel::R32(ctx.esp + 4) & ~1u); }
