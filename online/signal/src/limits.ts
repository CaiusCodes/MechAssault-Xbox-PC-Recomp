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

/**
 * An address as the server keeps it: the first 16 bytes of SHA-256(secret, address), hex. Enough to
 * count and block one address, not to read it back; the secret (ADDRESS_SECRET) stays on the server.
 */
export async function addressKey(address: string, secret: string): Promise<string> {
  return keyed(secret, address);
}

/** A guest key as the game makes it (net/signal_client.cpp NewGuestKey): 256 random bits, base64url. */
export function validGuestKey(key: string | null): key is string {
  return key !== null && /^[A-Za-z0-9_-]{43}$/.test(key);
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

/** STUN servers for Direct players, from the STUN setting: "stun:host:port" entries, comma-separated.
 * Anything else in it is dropped. */
export function stunServers(setting: string | undefined): string[] {
  return (setting ?? "").split(",").map((entry) => entry.trim())
    .filter((entry) => /^stun:[a-z0-9.-]{1,253}:[0-9]{1,5}$/.test(entry)).slice(0, 4);
}
