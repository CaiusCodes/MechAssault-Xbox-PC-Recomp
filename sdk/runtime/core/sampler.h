// mechassault-recomp patch (overnight audit 2026-12-06, from Breakdown's perf pass of 2026-12-05): a sampling profiler for the threads that make a frame, without an
// elevated profiler (ETW needs an administrator). With XBE_PROFILE set (Windows only), a host thread stops each watched
// thread every millisecond, reads where it is and walks its stack with the x64 unwind tables, and every
// XBE_PROFILE_SECONDS (default 10) logs each thread's busiest functions: by its own time (the sampled instruction) and
// with what it calls (anywhere in the stack). Names come from the PDBs beside the modules (dbghelp); recompiled title
// code is named by its guest address (sub_XXXXXXXX). A sample stopped in a kernel wait counts as waiting, the rest as
// the thread's work (a yield is a spin: work), and the percentages are of the work.
#pragma once

namespace sampler {

// the calling thread is sampled from now on, under this name (once per thread)
void Watch(const char* name);

}  // namespace sampler
