// Online Play's signalling server: a Cloudflare Worker with a Durable Object per game, one for the
// public list and one for the relay credentials (README.md). Adapted from DW Engine's
// apps/versus-signal/src/worker.ts (MIT, LICENSE-DW-ENGINE): the same routes shape, WebSocket
// snapshots for a client that speaks WebSocket only, and no dependencies.
import { DirectoryObject } from "./directory.ts";
import { newRoomId, PROTOCOL, validRoomId } from "./ids.ts";
import {
  addressKey, allowed, guestId, privacyOf, type RateLimit, seatsOf, stunServers, validCompat, validGuestKey,
  validMode, validName, validSealKey, validStandIn,
} from "./limits.ts";
import { type IssueResult, RelayLedger, type RelayEnv, relayEnabled } from "./relay.ts";
import { type ErrorReason, reject, Room, type RoomState, type Socket } from "./room.ts";

// The few Workers runtime types used here (no @cloudflare/workers-types dependency).
interface WebSocketLike extends Socket {
  accept(): void;
}
interface DurableObjectStateLike {
  acceptWebSocket(socket: WebSocketLike, tags: string[]): void;
  getWebSockets(tag?: string): WebSocketLike[];
  getTags(socket: WebSocketLike): string[];
  setWebSocketAutoResponse?(pair: unknown): void;
  storage: {
    get(key: string): Promise<unknown>;
    put(key: string, value: unknown): Promise<void>;
    delete(key: string): Promise<boolean | void>;
    deleteAll(): Promise<void>;
    deleteAlarm(): Promise<void>;
    getAlarm?(): Promise<number | null>;
    setAlarm(at: number): Promise<void>;
  };
}
interface Stub {
  fetch(request: Request): Promise<Response>;
}
interface Namespace {
  idFromName(name: string): unknown;
  get(id: unknown): Stub;
}
export interface Env extends RelayEnv {
  ROOMS: Namespace;
  DIRECTORY: Namespace;
  RELAY?: Namespace;
  HOST_LIMIT?: RateLimit;
  JOIN_LIMIT?: RateLimit;
  LIST_LIMIT?: RateLimit;
  /** The secret that addresses and guest keys are hashed with (a wrangler secret; the dev scripts
   * pass "local"). Unset, the server refuses everything but /v1/info. */
  ADDRESS_SECRET?: string;
  /** STUN servers for Direct players (limits.ts stunServers), so changing them needs no game update. */
  STUN?: string;
  /** The emergency switch (README.md, "Pausing Online Play"): "off" refuses every listing, game and
   * member and closes the games' rooms. Anything else, or unset, is on. */
  ONLINE_SWITCH?: string;
  /** The oldest game build that may play (the X-Online-Build header; none is build 0). Raised when a
   * game update fixes a security hole, so the builds that have it can no longer meet anyone. */
  MIN_BUILD?: string;
  /** A short line the games show while paused or too old, such as where to read why. */
  NOTICE?: string;
  /** The room's own relay (wsrelay.ts), a local proof of concept: "on" carries Private members'
   * datagrams over their room sockets. Anything else, or unset, is off. */
  WS_RELAY?: string;
  /** Frames the rooms may relay each UTC day, all rooms together (default wsrelay.ts RELAY_DAILY_FRAMES). */
  WS_RELAY_DAILY_FRAMES?: string;
  /** "allow" passes Direct members' loopback candidates, for the local tests whose players all use
   * 127.0.0.1. Never set on a deployed server. */
  LOCAL_TEST_LOOPBACK?: string;
}
declare const WebSocketPair: { new (): { 0: WebSocketLike; 1: WebSocketLike } };
declare const WebSocketRequestResponsePair: { new (request: string, response: string): unknown } | undefined;

const HOST_ATTEMPTS = 4;
const NO_STORE = { "Cache-Control": "no-store" };

function upgraded(client: WebSocketLike): Response {
  return new Response(null, { status: 101, webSocket: client } as ResponseInit);
}

function wantsSocket(request: Request): boolean {
  return request.headers.get("Upgrade") === "websocket";
}

/** One message on a socket that closes right after: the game's client speaks WebSocket only. */
function snapshot(text: string, reason: string): Response {
  const pair = new WebSocketPair();
  pair[1].accept();
  pair[1].send(text);
  pair[1].close(1000, reason);
  return upgraded(pair[0]);
}

function refused(reason: ErrorReason): Response {
  return snapshot(JSON.stringify({ type: "error", reason }), reason);
}

/** The caller's address as Cloudflare saw it, hashed (limits.ts addressKey). Never stored or sent
 * as it is. Null without the secret: the server is not set up. */
async function callerKey(request: Request, env: Env): Promise<string | null> {
  if (!env.ADDRESS_SECRET) return null;
  return addressKey(request.headers.get("CF-Connecting-IP") ?? "local", env.ADDRESS_SECRET);
}

/** The caller's guest id (limits.ts guestId), or null when it sent no valid guest key. */
async function callerGuest(request: Request, env: Env): Promise<string | null> {
  const key = request.headers.get("X-Online-Guest");
  if (!env.ADDRESS_SECRET || !validGuestKey(key)) return null;
  return guestId(key, env.ADDRESS_SECRET);
}

function directoryOf(env: Env): Stub {
  return env.DIRECTORY.get(env.DIRECTORY.idFromName("public"));
}

function ledgerOf(env: Env): Stub | null {
  return env.RELAY && relayEnabled(env) ? env.RELAY.get(env.RELAY.idFromName("relay")) : null;
}

export function paused(env: Env): boolean {
  return env.ONLINE_SWITCH === "off";
}

export function minBuild(env: Env): number {
  const n = Number(env.MIN_BUILD ?? 0);
  return Number.isSafeInteger(n) && n > 0 ? n : 0;
}

/** The notice for players: printable ASCII only, 160 characters at most (games show it as text). */
export function noticeOf(env: Env): string {
  return (env.NOTICE ?? "").replace(/[^ -~]/g, "").trim().slice(0, 160);
}

/** The caller's build (X-Online-Build, a whole number; none or anything else is 0). */
function buildOf(request: Request): number {
  const text = request.headers.get("X-Online-Build") ?? "";
  return /^[0-9]{1,9}$/.test(text) ? Number(text) : 0;
}

/** Why the switch or the build turns the caller away, or null: before any other check. */
function gate(request: Request, env: Env): ErrorReason | null {
  if (paused(env)) return "paused";
  if (buildOf(request) < minBuild(env)) return "update";
  return null;
}

/** What this server can do, so a game offers only that (GET /v1/info): Private Connection only
 * with "relay" listed, and the STUN servers Direct players use. Turning the relay on changes this
 * answer, not the game. Paused, it offers nothing, so a game too old to know the switch stops too. */
export function info(env: Env): {
  type: "info"; protocol: string; features: string[]; stun: string[]; status: "on" | "paused"; min_build?: number;
  notice?: string;
} {
  const features = ["public-games", "mesh"];
  if (ledgerOf(env)) features.push("relay");
  if (env.WS_RELAY === "on") features.push("ws-relay");
  if (!env.ADDRESS_SECRET || paused(env)) features.length = 0; // not set up or paused: nothing works
  const answer: ReturnType<typeof info> = {
    type: "info", protocol: PROTOCOL, features, stun: stunServers(env.STUN), status: paused(env) ? "paused" : "on",
  };
  if (minBuild(env)) answer.min_build = minBuild(env);
  if (noticeOf(env)) answer.notice = noticeOf(env);
  return answer;
}

async function listGames(request: Request, url: URL, env: Env): Promise<Response> {
  const compat = url.searchParams.get("compat") ?? "";
  const refuse = (reason: ErrorReason, status: number) =>
    wantsSocket(request) ? refused(reason) : Response.json({ error: reason }, { status, headers: NO_STORE });
  if (!validCompat(compat)) return refuse("bad-request", 400);
  const stop = gate(request, env);
  if (stop) return refuse(stop, 503);
  const address = await callerKey(request, env);
  if (!address) return refuse("unavailable", 503);
  if (!(await allowed(env.LIST_LIMIT, address))) return refuse("limit", 429);
  const result = await directoryOf(env).fetch(new Request(`https://directory/games?compat=${encodeURIComponent(compat)}`));
  if (!wantsSocket(request)) return result;
  return snapshot(await result.text(), "snapshot");
}

async function host(request: Request, url: URL, env: Env): Promise<Response> {
  const stop = gate(request, env);
  if (stop) return refused(stop);
  const address = await callerKey(request, env);
  if (!address) return refused("unavailable");
  if (!(await allowed(env.HOST_LIMIT, address))) return refused("limit");
  const guest = await callerGuest(request, env);
  if (!guest) return refused("bad-request");
  const name = url.searchParams.get("name") ?? "";
  const compat = url.searchParams.get("compat") ?? "";
  const mode = url.searchParams.get("mode") ?? "";
  const seats = seatsOf(url.searchParams.get("seats"));
  const privacy = privacyOf(url.searchParams.get("privacy"));
  const addr = url.searchParams.get("addr");
  if (!validName(name)) return refused("bad-name");
  if (!validCompat(compat) || !validMode(mode) || seats === null || privacy === null || !validStandIn(addr)) {
    return refused("bad-request");
  }
  const key = sealKeyOf(url);
  if (key === null) return refused("bad-request");
  for (let attempt = 0; attempt < HOST_ATTEMPTS; attempt++) {
    const id = newRoomId();
    const query = new URLSearchParams({ id, name, compat, mode, seats: String(seats), privacy, address, guest, addr, key });
    const response = await env.ROOMS.get(env.ROOMS.idFromName(id)).fetch(new Request(`https://room/host?${query}`, request));
    if (response.status !== 409) return response;
  }
  return new Response("No free room id.\n", { status: 503 });
}

/** The member's relay key ("key"): "" when none was given, null when one was given that is not a key. */
function sealKeyOf(url: URL): string | null {
  const key = url.searchParams.get("key");
  if (key === null || key === "") return "";
  return validSealKey(key) ? key : null;
}

async function join(request: Request, url: URL, id: string, env: Env): Promise<Response> {
  const stop = gate(request, env);
  if (stop) return refused(stop);
  const address = await callerKey(request, env);
  if (!address) return refused("unavailable");
  if (!(await allowed(env.JOIN_LIMIT, address))) return refused("limit");
  const guest = await callerGuest(request, env);
  if (!guest) return refused("bad-request");
  if (!validRoomId(id)) return refused("no-room");
  const name = url.searchParams.get("name") ?? "";
  const compat = url.searchParams.get("compat") ?? "";
  const privacy = privacyOf(url.searchParams.get("privacy"));
  const addr = url.searchParams.get("addr");
  if (!validName(name)) return refused("bad-name");
  if (!validCompat(compat) || privacy === null || !validStandIn(addr)) return refused("bad-request");
  const key = sealKeyOf(url);
  if (key === null) return refused("bad-request");
  const query = new URLSearchParams({ name, compat, privacy, address, guest, addr, key });
  return env.ROOMS.get(env.ROOMS.idFromName(id)).fetch(new Request(`https://room/join?${query}`, request));
}

export default {
  async fetch(request: Request, env: Env): Promise<Response> {
    const url = new URL(request.url);
    if (url.pathname === `/${PROTOCOL}/info`) {
      const text = JSON.stringify(info(env));
      if (wantsSocket(request)) return snapshot(text, "info");
      return new Response(text, { headers: { "Content-Type": "application/json", ...NO_STORE } });
    }
    if (request.method === "GET" && url.pathname === `/${PROTOCOL}/games`) return listGames(request, url, env);
    if (!wantsSocket(request)) return new Response("Online Play's signalling server speaks WebSocket.\n", { status: 426 });
    if (url.pathname === `/${PROTOCOL}/host`) return host(request, url, env);
    const joining = new RegExp(`^/${PROTOCOL}/join/([^/]+)$`).exec(url.pathname);
    if (joining) return join(request, url, decodeURIComponent(joining[1]), env);
    return new Response("Not found.\n", { status: 404 });
  },
};

/** One game's room (room.ts) on a Durable Object, its sockets kept across hibernation. */
export class RoomObject {
  #ctx: DurableObjectStateLike;
  #env: Env;
  #room: Room;

  constructor(ctx: DurableObjectStateLike, env: Env) {
    this.#ctx = ctx;
    this.#env = env;
    // A game's keep-alive ("ping") is answered without waking the object.
    if (ctx.setWebSocketAutoResponse && typeof WebSocketRequestResponsePair !== "undefined") {
      ctx.setWebSocketAutoResponse(new WebSocketRequestResponsePair("ping", "pong"));
    }
    const ledger = ledgerOf(env);
    const state: RoomState = {
      accept: (socket, tag) => ctx.acceptWebSocket(socket as WebSocketLike, [tag]),
      socket: (tag) => ctx.getWebSockets(tag)[0],
      sockets: () => ctx.getWebSockets(),
      tagOf: (socket) => ctx.getTags(socket as WebSocketLike)[0] ?? null,
      get: (key) => ctx.storage.get(key),
      put: (key, value) => ctx.storage.put(key, value),
      clear: async () => {
        await ctx.storage.deleteAlarm();
        await ctx.storage.deleteAll();
      },
      setAlarm: (at) => ctx.storage.setAlarm(at),
      publish: async (id, entry) => {
        const response = await directoryOf(env).fetch(new Request(`https://directory/register?id=${id}`, {
          method: "POST",
          headers: { "Content-Type": "application/json" },
          body: JSON.stringify(entry),
        }));
        return response.ok ? "listed" : "refused";
      },
    };
    state.allowLoopback = env.LOCAL_TEST_LOOPBACK === "allow";
    if (env.WS_RELAY === "on") {
      state.relayed = async (frames) => {
        const response = await directoryOf(env).fetch(new Request(`https://directory/relayed?frames=${frames}`, {
          method: "POST",
        }));
        if (!response.ok) return false; // fails closed: no answer, no relay
        return ((await response.json()) as { left?: boolean }).left === true;
      };
    } else if (ledger) {
      state.issue = async (room, member, address) => {
        const response = await ledger.fetch(new Request("https://relay/issue", {
          method: "POST",
          body: JSON.stringify({ room, member, address }),
        }));
        return response.ok ? (await response.json()) as IssueResult : { error: "failed" };
      };
      state.revoke = async (room, member) => {
        await ledger.fetch(new Request("https://relay/revoke", { method: "POST", body: JSON.stringify({ room, member }) }));
      };
    }
    this.#room = new Room(state, env.NOW ?? Date.now);
  }

  async fetch(request: Request): Promise<Response> {
    const url = new URL(request.url);
    const asked = url.searchParams;
    const pair = new WebSocketPair();
    if (url.pathname === "/host") {
      const opened = await this.#room.host(pair[1], {
        id: asked.get("id") ?? "",
        name: asked.get("name") ?? "",
        compat: asked.get("compat") ?? "",
        mode: asked.get("mode") ?? "",
        seats: Number(asked.get("seats")),
        privacy: asked.get("privacy") === "direct" ? "direct" : "private",
        address: asked.get("address") ?? "",
        guest: asked.get("guest") ?? "",
        addr: asked.get("addr") ?? "",
        key: asked.get("key") ?? "",
      });
      if (opened === false) return new Response(null, { status: 409 });
      if (opened === "limit") return refused("limit");
    } else {
      const compat = asked.get("compat") ?? "";
      // A refused member is never accepted by the object: its socket only hears why.
      const guest = asked.get("guest") ?? "";
      const addr = asked.get("addr") ?? "";
      const refusal = await this.#room.admits(compat, guest, addr);
      if (refusal) {
        pair[1].accept();
        reject(pair[1], refusal);
        return upgraded(pair[0]);
      }
      await this.#room.join(pair[1], {
        compat,
        name: asked.get("name") ?? "",
        privacy: asked.get("privacy") === "direct" ? "direct" : "private",
        address: asked.get("address") ?? "",
        guest,
        addr,
        key: asked.get("key") ?? "",
      });
    }
    return upgraded(pair[0]);
  }

  async webSocketMessage(socket: WebSocketLike, message: string | ArrayBuffer): Promise<void> {
    // Paused (a changed variable restarts every room, closing their sockets): a room still talking
    // closes, its members hear why and it leaves the list.
    if (paused(this.#env)) return this.#room.close("paused");
    await this.#room.message(socket, message);
  }

  async webSocketClose(socket: WebSocketLike): Promise<void> {
    await this.#room.closed(socket);
  }

  async webSocketError(socket: WebSocketLike): Promise<void> {
    await this.#room.closed(socket);
  }

  async alarm(): Promise<void> {
    if (paused(this.#env)) return this.#room.close("paused");
    await this.#room.alarm();
  }
}

/** The relay ledger (relay.ts) on its Durable Object. */
export class RelayObject extends RelayLedger {}

export { DirectoryObject };
