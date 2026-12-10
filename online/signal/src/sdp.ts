// The WebRTC messages a room passes between two members, checked, and without candidates at addresses
// no peer can be at (loopback, multicast, broadcast, unspecified), which would only point a player's
// game at its own PC or network.
import { ipv6Bytes, MAX_CANDIDATE, MAX_SDP } from "./limits.ts";

/** What one member sends another through the room. `gen` counts the connections between the two
 * (a re-dial is the next one). */
export type Signal =
  | { kind: "description"; type: "offer" | "answer"; sdp: string; gen: number }
  | { kind: "candidate"; candidate: string; mid: string; gen: number };

const MAX_GEN = 1_000_000;
const MAX_LINES = 256;

function validGen(gen: unknown): gen is number {
  return Number.isInteger(gen) && (gen as number) >= 0 && (gen as number) <= MAX_GEN;
}

/** A signal as the room takes it, or null when it is not one. */
export function parseSignal(data: unknown): Signal | null {
  if (typeof data !== "object" || data === null) return null;
  const value = data as Record<string, unknown>;
  if (!validGen(value.gen)) return null;
  if (value.kind === "description") {
    const { type, sdp } = value;
    if (type !== "offer" && type !== "answer") return null;
    if (typeof sdp !== "string" || sdp.length === 0 || sdp.length > MAX_SDP || sdp.includes("\u0000")) return null;
    if (sdp.split("\n").length > MAX_LINES) return null;
    return { kind: "description", type, sdp, gen: value.gen as number };
  }
  if (value.kind === "candidate") {
    const { candidate, mid } = value;
    if (typeof candidate !== "string" || candidate.length === 0 || candidate.length > MAX_CANDIDATE) return null;
    if (/[\r\n\u0000]/.test(candidate)) return null;
    if (typeof mid !== "string" || !/^[A-Za-z0-9_-]{1,16}$/.test(mid)) return null;
    return { kind: "candidate", candidate, mid, gen: value.gen as number };
  }
  return null;
}

const IPV4 = /^(25[0-5]|2[0-4]\d|1\d\d|[1-9]?\d)(\.(25[0-5]|2[0-4]\d|1\d\d|[1-9]?\d)){3}$/;

function v4Bytes(text: string): number[] | null {
  return IPV4.test(text) ? text.split(".").map(Number) : null;
}

function neverV4(a: number[]): boolean {
  return a[0] === 0 || a[0] === 127 || a[0] >= 224;
}

/**
 * An address no peer can be at, or not an address: unspecified (0.0.0.0/8, ::), loopback (127.0.0.0/8,
 * ::1), multicast (224.0.0.0/4, ff00::/8), reserved and broadcast (240.0.0.0/4), the same inside an
 * IPv4-mapped IPv6 address. A candidate naming one could only aim a player's connectivity checks at
 * their own PC or a whole network, so the room passes none (the game refuses them too:
 * online/net/privacy.cpp NeverAPeer). Private and link-local addresses pass: players on one LAN.
 */
export function neverAPeer(address: string, allowLoopback = false): boolean {
  const v4 = v4Bytes(address);
  if (v4) return !(allowLoopback && v4[0] === 127) && neverV4(v4);
  const b = ipv6Bytes(address);
  if (!b) return true;
  if (b.slice(0, 10).every((x) => x === 0) && ((b[10] === 255 && b[11] === 255) || (b[10] === 0 && b[11] === 0))) {
    if (b[10] === 0 && b.slice(12, 15).every((x) => x === 0) && b[15] <= 1) return true;
    return neverV4(b.slice(12));
  }
  return b[0] === 255;
}

/** The address field of a candidate line, or null when it is not one. */
function candidateAddress(line: string): string | null {
  const body = line.startsWith("a=") ? line.slice(2) : line;
  const fields = body.trim().split(/\s+/);
  return fields.length >= 8 && fields[0].startsWith("candidate:") ? fields[4] : null;
}

/** A member's signal without candidates at addresses no peer can be at, or null when it was one. */
export function withoutNeverPeers(signal: Signal, allowLoopback = false): Signal | null {
  if (signal.kind === "candidate") {
    const address = candidateAddress(signal.candidate);
    return address !== null && neverAPeer(address, allowLoopback) ? null : signal;
  }
  const eol = signal.sdp.includes("\r\n") ? "\r\n" : "\n";
  const kept = signal.sdp.split(/\r?\n/).filter((line) => {
    if (!line.startsWith("a=candidate:")) return true;
    const address = candidateAddress(line);
    return address === null || !neverAPeer(address, allowLoopback);
  });
  return { ...signal, sdp: kept.join(eol) };
}
