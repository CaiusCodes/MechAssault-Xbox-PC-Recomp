// What the server takes from a game, and its limits against abuse. Adapted from DW Engine's
// apps/versus-signal/src/limits.ts (MIT, LICENSE-DW-ENGINE): the same nickname rule and rate-limit
// binding; more rooms, more seats and more than one open room per address (CGNAT), and addresses kept
// only as keyed hashes.

/** The most games the public list keeps at once (all titles), and the most one answer lists. */
export const MAX_LISTED_GAMES = 300;
export const MAX_LIST_ANSWER = 100;
/** Open games one address may host at a time: several players can share one CGNAT address. */
export const OPEN_GAMES_PER_ADDRESS = 3;
/** The most players a room seats, host included (MechAssault's session limit is 8). */
export const MAX_SEATS = 8;
/** A nickname's longest length, in letters (an Xbox gamertag is 15). */
export const NAME_LENGTH = 16;
/** A message from a game over this is not an offer, an answer or a candidate. */
export const MAX_MESSAGE = 16 * 1024;
/** An SDP description, and one candidate line, at most. */
export const MAX_SDP = 8 * 1024;
export const MAX_CANDIDATE = 512;
/** Signal messages one member may send in a room per SIGNAL_WINDOW_MS (a mesh of 8 with re-dials
 * needs a few hundred; a flood is cut off). */
export const SIGNAL_BUDGET = 600;
export const SIGNAL_WINDOW_MS = 10 * 60 * 1000;

/**
 * A nickname: letters (with the Latin accents), digits, spaces and . _ ' -, at most NAME_LENGTH, no
 * spaces at the ends. Nothing free-form reaches other players.
 */
const NAME = /^[A-Za-z0-9À-ÖØ-öø-ɏ._' -]+$/u;

export function validName(name: string): boolean {
  return [...name].length <= NAME_LENGTH && name.trim() === name && name.length > 0 && NAME.test(name);
}

/** A compatibility key: the title, its version and its content (DLC) sum, as the game makes it.
 * Games only see and join games of their own key. */
export function validCompat(compat: string): boolean {
  return /^[a-z0-9][a-z0-9._-]{0,63}$/.test(compat);
}

/** A game type as the title names it ("destruction", "ctf"...). */
export function validMode(mode: string): boolean {
  return /^[a-z0-9-]{1,24}$/.test(mode);
}

/** How a player connects: through the relay only, or straight to the others (their address shown). */
export type Privacy = "private" | "direct";

export function privacyOf(value: string | null): Privacy | null {
  return value === "private" || value === "direct" ? value : null;
}

/** How many seats a host asked for: 2 to MAX_SEATS, or null. */
export function seatsOf(asked: string | null): number | null {
  const seats = Number(asked ?? String(MAX_SEATS));
  return Number.isInteger(seats) && seats >= 2 && seats <= MAX_SEATS ? seats : null;
}

/** The Workers Rate Limiting binding (wrangler.toml: ratelimits); it counts per Cloudflare location. */
export interface RateLimit {
  limit(options: { key: string }): Promise<{ success: boolean }>;
}

/** Whether a key may go on; with no binding (local tests) it always may. */
export async function allowed(limiter: RateLimit | undefined, key: string): Promise<boolean> {
  if (!limiter) return true;
  return (await limiter.limit({ key })).success;
}

/** An IPv4 address's four bytes, or null when it is not one (dotted decimal, no leading zeros). */
export function ipv4Bytes(text: string): number[] | null {
  const m = /^(\d{1,3})\.(\d{1,3})\.(\d{1,3})\.(\d{1,3})$/.exec(text);
  if (!m) return null;
  const bytes = m.slice(1).map(Number);
  return bytes.every((b, i) => b <= 255 && String(b) === m[i + 1]) ? bytes : null;
}

/** An IPv6 address's sixteen bytes (an IPv4 address in its last 32 bits allowed), or null. */
export function ipv6Bytes(address: string): number[] | null {
  let text = address.toLowerCase();
  const last = text.lastIndexOf(":");
  if (last < 0) return null;
  let v4: number[] | null = null;
  if (text.indexOf(".", last) >= 0) {
    v4 = ipv4Bytes(text.slice(last + 1));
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

/**
 * The part of a caller's address that limits count: an IPv4 address whole, an IPv6 address's /64
 * (one home network; its devices and privacy addresses change only the rest, so counting whole
 * IPv6 addresses would let one PC take a new one for each request).
 */
export function limitedAddress(address: string): string {
  if (ipv4Bytes(address)) return address;
  const b = ipv6Bytes(address);
  if (!b) return address;
  const groups: string[] = [];
  for (let i = 0; i < 8; i += 2) groups.push(((b[i] << 8) | b[i + 1]).toString(16));
  return `${groups.join(":")}::/64`;
}

/**
 * An address as the server keeps it: the first 16 bytes of SHA-256(secret, address), hex. Enough to
 * count and block one address, not to read it back; the secret (ADDRESS_SECRET) stays on the server.
 */
export async function addressKey(address: string, secret: string): Promise<string> {
  return keyed(secret, limitedAddress(address));
}

/** A guest key as the game makes it (net/signal_client.cpp NewGuestKey): 256 random bits, base64url. */
export function validGuestKey(key: string | null): key is string {
  return key !== null && /^[A-Za-z0-9_-]{43}$/.test(key);
}

/** A member's public key for the room's relay (net/relay_seal.h SealKey::PublicText): 32 bytes, base64url. */
export function validSealKey(key: string | null): key is string {
  return key !== null && /^[A-Za-z0-9_-]{42}[AEIMQUYcgkosw048]$/.test(key);
}

/**
 * A player's guest id: the first 16 bytes of SHA-256(secret, "guest", key), hex. The game keeps its
 * key between runs and sends it with each connection (X-Online-Guest), so the same player has the
 * same id: no account, name or password, and the key itself is never kept.
 */
export async function guestId(key: string, secret: string): Promise<string> {
  return keyed(secret, `guest\u0000${key}`);
}

async function keyed(secret: string, text: string): Promise<string> {
  const data = new TextEncoder().encode(`${secret}\u0000${text}`);
  const digest = new Uint8Array(await crypto.subtle.digest("SHA-256", data));
  return [...digest.slice(0, 16)].map((byte) => byte.toString(16).padStart(2, "0")).join("");
}

/**
 * A player's stand-in address: what its game uses as its own address and what the other players'
 * games see for it, in place of any real one. The game picks one at random each run, 10.x.y.z with
 * z from 1 to 254. Two members of a room never share one.
 */
export function validStandIn(address: string | null): address is string {
  const m = /^10\.([0-9]{1,3})\.([0-9]{1,3})\.([0-9]{1,3})$/.exec(address ?? "");
  if (!m) return false;
  const [b, c, d] = [Number(m[1]), Number(m[2]), Number(m[3])];
  return b <= 255 && c <= 255 && d >= 1 && d <= 254 && address === `10.${b}.${c}.${d}`;
}

/** The largest announcement a host's game may list (MechAssault's is 273 bytes), and how often a
 * room takes a new one. */
export const MAX_BEACON = 512;
export const BEACON_SPACING_MS = 10 * 1000;

/** A game's announcement as a host lists it: the port its game sent it to and its bytes, base64url.
 * Searching games see it as if their LAN had carried it (the game's own checks still apply). */
export interface Beacon {
  port: number;
  data: string;
}

export function validBeacon(value: unknown): value is Beacon {
  if (typeof value !== "object" || value === null) return false;
  const { port, data } = value as Beacon;
  if (!Number.isInteger(port) || port < 1 || port > 65535) return false;
  if (typeof data !== "string" || !/^[A-Za-z0-9_-]+$/.test(data) || data.length % 4 === 1) return false;
  const bytes = Math.floor((data.length * 3) / 4);
  return bytes >= 1 && bytes <= MAX_BEACON;
}

/** STUN servers for Direct players, from the STUN setting: "stun:host:port" entries, comma-separated.
 * Anything else in it is dropped. */
export function stunServers(setting: string | undefined): string[] {
  return (setting ?? "").split(",").map((entry) => entry.trim())
    .filter((entry) => /^stun:[a-z0-9.-]{1,253}:[0-9]{1,5}$/.test(entry)).slice(0, 4);
}
