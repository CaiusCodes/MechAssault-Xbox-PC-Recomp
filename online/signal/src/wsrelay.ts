// The room's own relay (a local proof of concept, off unless WS_RELAY is "on"): a Private member's game
// datagrams go over its room WebSocket as binary frames and the room passes them to the other members'
// sockets. A Private member then runs no ICE at all, so no address of its PC ever leaves it, and the
// relay costs nothing past the Free plan: when the account's daily allowance is used up, Cloudflare
// refuses further requests instead of billing (it fails closed).
//
// A frame, either way (all numbers big-endian):
//   u8 version (1), then 1 to MAX_PER_FRAME entries of: u16 member number, u16 length, length bytes.
// From a game the member number says whom the datagram is for; from the room, whom it came from. The
// room never reads a sender from a frame: it is the socket's own member tag. A frame that does not
// parse exactly is dropped whole.
//
// Costs (https://developers.cloudflare.com/durable-objects/platform/pricing/, read 2026-12-10): each
// incoming WebSocket message counts as 1/20 of a Durable Object request against the account's
// 100,000 a day; outgoing messages are free. A game batches the datagrams of one update into one frame
// (one entry per other member), so an 8-player game costs 8 frames per update, not 56.

/** Frame version 1. */
export const RELAY_VERSION = 1;
/** Entries one frame may carry: up to seven other members, and room for a second update. */
export const RELAY_MAX_PER_FRAME = 16;
/** A datagram's largest size: the game's own limit (1472) plus the 4-byte port header and 28 bytes of
 * end-to-end encryption (a game seals each datagram for its receiver; the room cannot read it). */
export const RELAY_MAX_DATAGRAM = 1472 + 4 + 28;
/** A whole frame's largest size. */
export const RELAY_MAX_FRAME = 1 + RELAY_MAX_PER_FRAME * (4 + RELAY_MAX_DATAGRAM);

/** One member's allowance each second, as the game itself sends at most (net/session.cpp: 200
 * datagrams and 64 KB a second to each member): over it, datagrams are dropped... */
export const RELAY_DATAGRAMS_PER_SECOND = 7 * 200;
export const RELAY_BYTES_PER_SECOND = 7 * 64 * 1024;
export const RELAY_FRAMES_PER_SECOND = 200;
/** ...and a member who sends more than this many frames in one second is cut off: every frame costs
 * the account a request even when the room drops it, so a flood is stopped at its socket. */
export const RELAY_FLOOD_FRAMES = 2 * RELAY_FRAMES_PER_SECOND;
/** The rooms report the frames they took to the directory each this many, for the account's daily
 * relay budget (WS_RELAY_DAILY_FRAMES). */
export const RELAY_REPORT_EVERY = 1000;
/** The daily budget when WS_RELAY_DAILY_FRAMES is not set: 60% of the Free plan's 100,000 requests at
 * 20 frames each, leaving the rest for listing, hosting, joining and signalling. */
export const RELAY_DAILY_FRAMES = 1_200_000;
/** A member that keeps sending after it heard the relay is full is cut off after this many frames. */
export const RELAY_AFTER_FULL = 50;

export interface RelayEntry {
  member: number;
  data: Uint8Array;
}

/** A member's number from its tag ("m3" is 3), or null. */
export function memberNumber(tag: string): number | null {
  const m = /^m([1-9][0-9]{0,2})$/.exec(tag);
  return m ? Number(m[1]) : null;
}

function bytesOf(frame: ArrayBuffer | Uint8Array): Uint8Array {
  return frame instanceof Uint8Array ? frame : new Uint8Array(frame);
}

/** A frame's entries, or null when it is not exactly a version-1 frame within the limits. */
export function parseFrame(frame: ArrayBuffer | Uint8Array): RelayEntry[] | null {
  const b = bytesOf(frame);
  if (b.length < 1 + 4 + 1 || b.length > RELAY_MAX_FRAME || b[0] !== RELAY_VERSION) return null;
  const entries: RelayEntry[] = [];
  let at = 1;
  while (at < b.length) {
    if (entries.length === RELAY_MAX_PER_FRAME || b.length - at < 4) return null;
    const member = (b[at] << 8) | b[at + 1];
    const length = (b[at + 2] << 8) | b[at + 3];
    at += 4;
    if (member < 1 || member > 999 || length < 1 || length > RELAY_MAX_DATAGRAM || b.length - at < length) return null;
    entries.push({ member, data: b.subarray(at, at + length) });
    at += length;
  }
  return entries;
}

/** A frame of the given entries (each within the limits; at most RELAY_MAX_PER_FRAME). */
export function buildFrame(entries: RelayEntry[]): Uint8Array {
  const size = entries.reduce((n, e) => n + 4 + e.data.length, 1);
  const out = new Uint8Array(size);
  out[0] = RELAY_VERSION;
  let at = 1;
  for (const e of entries) {
    out[at] = e.member >> 8;
    out[at + 1] = e.member & 255;
    out[at + 2] = e.data.length >> 8;
    out[at + 3] = e.data.length & 255;
    out.set(e.data, at + 4);
    at += 4 + e.data.length;
  }
  return out;
}

/** One member's use of the relay in the current second, in memory only (a hibernation forgets it,
 * which only restarts a second). */
export class RelayAllowance {
  #since = 0;
  #frames = 0;
  #datagrams = 0;
  #bytes = 0;
  dropped = 0;

  /** Counts a frame: "cut" when the member floods, else whether the frame may go on at all. */
  frame(now: number): "ok" | "cut" {
    if (now - this.#since >= 1000) {
      this.#since = now;
      this.#frames = 0;
      this.#datagrams = 0;
      this.#bytes = 0;
    }
    this.#frames++;
    return this.#frames > RELAY_FLOOD_FRAMES ? "cut" : "ok";
  }

  /** Whether one datagram of this size fits the member's allowance this second. */
  datagram(size: number): boolean {
    if (this.#frames > RELAY_FRAMES_PER_SECOND || this.#datagrams + 1 > RELAY_DATAGRAMS_PER_SECOND ||
      this.#bytes + size > RELAY_BYTES_PER_SECOND) {
      this.dropped++;
      return false;
    }
    this.#datagrams++;
    this.#bytes += size;
    return true;
  }
}

/** The day a frame counts against (UTC, as Cloudflare's daily allowances reset at 00:00 UTC). */
export function relayDay(now: number): string {
  return new Date(now).toISOString().slice(0, 10);
}
