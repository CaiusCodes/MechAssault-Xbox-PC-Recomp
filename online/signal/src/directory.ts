// The public game list: one Durable Object ("public") that keeps the listed games of every title.
// Adapted from DW Engine's apps/versus-signal/src/directory.ts (MIT, LICENSE-DW-ENGINE): the rooms
// register, update and remove themselves, and the list answers only public fields. Changed: games are
// keyed by an internal room id (no join code), a listing never holds an address (only the hashed key
// used for the per-address limit, never answered), and a room keeps its entry fresh itself.
import {
  type Beacon, MAX_LIST_ANSWER, MAX_LISTED_GAMES, MAX_SEATS, OPEN_GAMES_PER_ADDRESS, validBeacon, validStandIn,
} from "./limits.ts";
import { RELAY_DAILY_FRAMES, relayDay } from "./wsrelay.ts";

/** A room refreshes its entry every ROOM_REFRESH_MS; one not refreshed for ENTRY_MAX_AGE_MS goes. */
export const ROOM_REFRESH_MS = 5 * 60 * 1000;
export const ENTRY_MAX_AGE_MS = 12 * 60 * 1000;

/** A game as the list shows it (GET /v1/games). */
export interface GameListing {
  id: string;
  compat: string;
  mode: string;
  hostName: string;
  players: number;
  capacity: number;
  /** In the lobby (staging), or playing; a game that plays takes players only while `open`. */
  phase: "lobby" | "playing";
  open: boolean;
  createdAt: number;
  updatedAt: number;
  /** The host's stand-in address (limits.ts validStandIn), never a real one. */
  addr: string;
  /** The host's game announcement, for searching games (limits.ts Beacon); null until it has one. */
  beacon: Beacon | null;
}

/** A listing plus what only the directory keeps: the host address's key, for the per-address limit. */
export interface DirectoryEntry extends GameListing {
  addressKey: string;
}

interface DirectoryState {
  storage: {
    get(key: string): Promise<unknown>;
    put(key: string, value: unknown): Promise<void>;
  };
}

function shown(entry: DirectoryEntry): GameListing {
  const { addressKey: _key, ...listing } = entry;
  return listing;
}

export function validEntry(entry: unknown, id: string): entry is DirectoryEntry {
  if (typeof entry !== "object" || entry === null) return false;
  const e = entry as DirectoryEntry;
  return e.id === id &&
    Number.isInteger(e.capacity) && e.capacity >= 2 && e.capacity <= MAX_SEATS &&
    Number.isInteger(e.players) && e.players >= 1 && e.players <= e.capacity &&
    (e.phase === "lobby" || e.phase === "playing") && typeof e.open === "boolean" &&
    typeof e.compat === "string" && typeof e.mode === "string" && typeof e.hostName === "string" &&
    typeof e.addressKey === "string" && Number.isFinite(e.createdAt) && Number.isFinite(e.updatedAt) &&
    validStandIn(e.addr) && (e.beacon === null || validBeacon(e.beacon));
}

export class DirectoryObject {
  #ctx: DirectoryState;
  #now: () => number;

  #relayDaily: number;

  constructor(ctx: DirectoryState, env?: { NOW?: () => number; WS_RELAY_DAILY_FRAMES?: string }, now?: () => number) {
    this.#ctx = ctx;
    this.#now = now ?? env?.NOW ?? Date.now;
    const daily = Number(env?.WS_RELAY_DAILY_FRAMES ?? RELAY_DAILY_FRAMES);
    // A setting that is not a number spends nothing rather than guessing.
    this.#relayDaily = Number.isFinite(daily) && daily >= 0 ? daily : 0;
  }

  async #entries(): Promise<DirectoryEntry[]> {
    const stored = await this.#ctx.storage.get("games");
    const now = this.#now();
    return (Array.isArray(stored) ? (stored as DirectoryEntry[]) : []).filter((e) => now - e.updatedAt < ENTRY_MAX_AGE_MS);
  }

  async #save(entries: DirectoryEntry[]): Promise<void> {
    await this.#ctx.storage.put("games", entries.slice(-MAX_LISTED_GAMES));
  }

  async fetch(request: Request): Promise<Response> {
    const url = new URL(request.url);
    if (request.method === "GET" && url.pathname === "/games") return this.#list(url);
    if (request.method === "POST" && url.pathname === "/relayed") return this.#relayed(url);
    if (request.method !== "POST" || url.pathname !== "/register") return new Response("Not found.\n", { status: 404 });
    const id = url.searchParams.get("id");
    if (!id) return new Response("Missing room id.\n", { status: 400 });
    const body = await request.json().catch(() => undefined);
    if (body === undefined) return new Response("Invalid JSON.\n", { status: 400 });
    return this.#register(id, body);
  }

  /** The rooms' relay frames, counted per UTC day against WS_RELAY_DAILY_FRAMES (the directory is the
   * one object every room already talks to). A room reports every RELAY_REPORT_EVERY frames, so the
   * budget may be passed by less than that many per room. */
  async #relayed(url: URL): Promise<Response> {
    const frames = Number(url.searchParams.get("frames"));
    if (!Number.isInteger(frames) || frames < 0 || frames > 1_000_000) return new Response("Bad count.\n", { status: 400 });
    const key = `relayed:${relayDay(this.#now())}`;
    const total = (((await this.#ctx.storage.get(key)) as number | undefined) ?? 0) + frames;
    if (frames > 0) await this.#ctx.storage.put(key, total);
    return Response.json({ total, left: total < this.#relayDaily });
  }

  /** The games of one compatibility key a game may join or watch fill: the lobby ones, and playing
   * ones that take players, oldest first. */
  async #list(url: URL): Promise<Response> {
    const compat = url.searchParams.get("compat") ?? "";
    const games = (await this.#entries())
      .filter((e) => e.compat === compat && (e.phase === "lobby" || e.open) && e.players < e.capacity)
      .sort((a, b) => a.createdAt - b.createdAt)
      .slice(0, MAX_LIST_ANSWER)
      .map(shown);
    // typed like every other message: a game's client keeps only messages that name their type
    return Response.json({ type: "games", games }, { headers: { "Cache-Control": "no-store" } });
  }

  /** A room lists itself, updates its entry, or (null) leaves. A new game is refused (409) while the
   * list is full or its host's address hosts OPEN_GAMES_PER_ADDRESS already. */
  async #register(id: string, body: unknown): Promise<Response> {
    const entries = await this.#entries();
    const current = entries.find((e) => e.id === id);
    const others = entries.filter((e) => e.id !== id);
    if (body === null) {
      await this.#save(others);
      return new Response(null, { status: 204 });
    }
    if (!validEntry(body, id)) return new Response("Invalid listing.\n", { status: 400 });
    if (!current) {
      if (others.length >= MAX_LISTED_GAMES) return new Response("The list is full.\n", { status: 409 });
      if (others.filter((e) => e.addressKey === body.addressKey).length >= OPEN_GAMES_PER_ADDRESS) {
        return new Response("This address hosts enough games.\n", { status: 409 });
      }
    }
    others.push({ ...body, createdAt: current?.createdAt ?? body.createdAt, updatedAt: this.#now() });
    await this.#save(others);
    return new Response(null, { status: 204 });
  }
}
