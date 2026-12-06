// Voice lines finish (always on, j 2026-11-26: German testers found it sounds right). MechAssault's radio lines are long tracks in
// Audio\SFX_<language>.d1Bank (275 of them, most the same length in every language: the dubs were laid on the English
// timeline), streamed in 1.49 s packets on one voice stream. The sound emitter update (Rev 1 0x19CF30, 2002 0x1838A0)
// deletes a line's entry once the stream player calls it done, and the deletion (0x19CFFD..0x19D031) discontinues and
// flushes the stream. The player (Rev 1 0x33B82) waits for DSSTREAMSTATUS_PLAYING to clear after its last packet; the
// runtime never reported that bit until the 2026-12 player report (dsound.cpp GetStatus), so every line was called done
// with its last three packets (about 4.4 s) still queued and lost its end: GitHub issue #1 in German, Mission 1's
// opening line and the one after it in English. (scratch/rev1/voice_bank.py decodes the banks; XBE_SNDLOG=1 logs each
// stop, the levels after it and what was kept.)
// Two [[hook]]s (config/mechassault.toml) still put that cleanup between dsound::LetFinish(true) and (false), for a line
// the emitter ends before its stream has played out: the stream keeps what it is saying up to its next pause and plays
// it before the next line, which waits for it instead of overlapping it. A stop that falls in a pause changes nothing.
#include <cstdint>

#include "cpu/x86_context.h"
#include "xdk/dsound.h"

void MechAssaultVoiceEndBegin(X86Context&, uint8_t*) { dsound::LetFinish(true); }
void MechAssaultVoiceEndDone(X86Context&, uint8_t*) { dsound::LetFinish(false); }
