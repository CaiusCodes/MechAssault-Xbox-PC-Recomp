// The WebRTC messages a room passes between two members, checked; and, for a member who chose Private
// Connection, stripped of everything that could carry its address. The game's own transport already
// sends only relay candidates in Private mode (online/net/privacy.cpp); this is the server's second
// line, so a game with a bug or an old build still cannot hand its address to the others.
import { MAX_CANDIDATE, MAX_SDP } from "./limits.ts";

/** What one member sends another through the room. `gen` counts the connections between the two
 * (a re-dial with new relay credentials is the next one). */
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
const IPV6 = /^[0-9A-Fa-f:.]{2,45}$/;

function v4Bytes(text: string): number[] | null {
  return IPV4.test(text) ? text.split(".").map(Number) : null;
}

function v6Bytes(address: string): number[] | null {
  let text = address.toLowerCase();
  const last = text.lastIndexOf(":");
  if (last < 0) return null;
  let v4: number[] | null = null;
  if (text.indexOf(".", last) >= 0) {
    v4 = v4Bytes(text.slice(last + 1));
    if (!v4) return null;
    text = `${text.slice(0, last + 1)}0:0`;
  }
  const halves = text.split("::");
  if (halves.length > 2) return null;
  const groups = (part: string) => (part === "" ? [] : part.split(":"));
  const head = groups(halves[0]);
  const tail = halves.length === 2 ? groups(halves[1]) : [];
  if ([...head, ...tail].some((g) => !/^[0-9a-f]{1,4}$/.test(g))) return null;
  if (halves.length === 1 ? head.length !== 8 : head.length + tail.length > 7) return null;
  const all = [...head, ...Array<string>(8 - head.length - tail.length).fill("0"), ...tail].map((g) => parseInt(g, 16));
  const bytes = all.flatMap((g) => [g >> 8, g & 255]);
  if (v4) bytes.splice(12, 4, ...v4);
  return bytes;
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
export function neverAPeer(address: string): boolean {
  const v4 = v4Bytes(address);
  if (v4) return neverV4(v4);
  const b = v6Bytes(address);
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

/** A Direct member's signal without candidates at addresses no peer can be at, or null when it was one. */
export function withoutNeverPeers(signal: Signal): Signal | null {
  if (signal.kind === "candidate") {
    const address = candidateAddress(signal.candidate);
    return address !== null && neverAPeer(address) ? null : signal;
  }
  const eol = signal.sdp.includes("\r\n") ? "\r\n" : "\n";
  const kept = signal.sdp.split(/\r?\n/).filter((line) => {
    if (!line.startsWith("a=candidate:")) return true;
    const address = candidateAddress(line);
    return address === null || !neverAPeer(address);
  });
  return { ...signal, sdp: kept.join(eol) };
}

/**
 * A candidate line ("candidate:..." or "a=candidate:...") rebuilt as a relay candidate with nothing
 * but its relay address, or null when it is anything else: host, server or peer reflexive, TCP, a
 * host name (mDNS), or not a candidate. The related address is always 0.0.0.0 port 0, and any
 * extension (network id, ufrag...) is dropped.
 */
export function relayCandidate(line: string): string | null {
  const prefix = line.startsWith("a=") ? "a=" : "";
  const fields = line.slice(prefix.length).trim().split(/\s+/);
  if (fields.length < 8 || !fields[0].startsWith("candidate:")) return null;
  const [first, component, transport, priority, address, port, typ, type] = fields;
  const foundation = first.slice("candidate:".length);
  if (!/^[A-Za-z0-9+/]{1,32}$/.test(foundation)) return null;
  if (!/^[12]$/.test(component) || transport.toUpperCase() !== "UDP") return null;
  if (!/^\d{1,10}$/.test(priority) || !/^\d{1,5}$/.test(port) || Number(port) > 65535) return null;
  if (typ !== "typ" || type !== "relay") return null;
  if (!IPV4.test(address) && !(address.includes(":") && IPV6.test(address))) return null;
  if (neverAPeer(address)) return null;
  return `${prefix}candidate:${foundation} ${component} UDP ${priority} ${address} ${port} typ relay raddr 0.0.0.0 rport 0`;
}

/**
 * A Private member's description with no address of its own left in it: relay candidates only
 * (relayCandidate), the connection and origin lines' addresses replaced, any RTCP address line gone.
 */
export function relayOnlySdp(sdp: string): string {
  const eol = sdp.includes("\r\n") ? "\r\n" : "\n";
  const lines: string[] = [];
  for (const raw of sdp.split(/\r?\n/)) {
    const line = raw.trimEnd();
    if (line.startsWith("a=candidate:")) {
      const relay = relayCandidate(line);
      if (relay) lines.push(relay);
    } else if (line.startsWith("c=")) {
      lines.push("c=IN IP4 0.0.0.0");
    } else if (line.startsWith("o=")) {
      const fields = line.split(" ");
      lines.push(fields.length >= 6 ? [...fields.slice(0, 3), "IN", "IP4", "127.0.0.1"].join(" ") : "o=- 0 0 IN IP4 127.0.0.1");
    } else if (line.startsWith("a=rtcp:")) {
      continue;
    } else {
      lines.push(line);
    }
  }
  while (lines.length > 0 && lines[lines.length - 1] === "") lines.pop();
  return lines.join(eol) + eol;
}

/** A signal from a Private member as the others may see it, or null when nothing of it may pass. */
export function forPrivate(signal: Signal): Signal | null {
  if (signal.kind === "description") return { ...signal, sdp: relayOnlySdp(signal.sdp) };
  const candidate = relayCandidate(signal.candidate);
  return candidate ? { ...signal, candidate } : null;
}
