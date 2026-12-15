// Online Play's signalling server: a Cloudflare Worker with a Durable Object per room (README.md).
// Adapted from DW Engine's apps/versus-signal/src/worker.ts (MIT, LICENSE-DW-ENGINE): the same routes
// shape, WebSocket snapshots for a client that speaks WebSocket only, and no dependencies.
//
// Invitation only (j, 2026-12-10): no list of games. A host gets a room code; a player who has it
// looks the room up and joins it. The server only introduces the players of one room to each other:
// their games then talk directly, over their own encrypted connections. Nothing they play passes
// through it.
import { CODE_LENGTH, newRoomCode, PROTOCOL, roomCodeOf } from "./ids.ts";
import {
  addressKey, allowed, guestId, type RateLimit, seatsOf, stunServers, validCompat, validGuestKey, validMode, validName,
  validStandIn,
} from "./limits.ts";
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
export interface Env {
  ROOMS: Namespace;
  HOST_LIMIT?: RateLimit;
  JOIN_LIMIT?: RateLimit;
  LOOKUP_LIMIT?: RateLimit;
  /** The secret that addresses and guest keys are hashed with (a wrangler secret; the dev scripts
   * pass "local"). Unset, the server refuses everything but /v1/info. */
  ADDRESS_SECRET?: string;
  /** STUN servers (limits.ts stunServers), so changing them needs no game update. */
  STUN?: string;
  /** The emergency switch (README.md, "Pausing Online Play"): "off" refuses every lookup, room and
   * member and closes the open rooms. Anything else, or unset, is on. */
  ONLINE_SWITCH?: string;
  /** The oldest game build that may play (the X-Online-Build header; none is build 0). Raised when a
   * game update fixes a security hole, so the builds that have it can no longer meet anyone. */
  MIN_BUILD?: string;
  /** A short line the games show while paused or too old, such as where to read why. */
  NOTICE?: string;
  /** "allow" passes members' loopback candidates, for the local tests whose players all use
   * 127.0.0.1. Never set on a deployed server. */
  LOCAL_TEST_LOOPBACK?: string;
  /** The tests' clock. */
  NOW?: () => number;
}
declare const WebSocketPair: { new (): { 0: WebSocketLike; 1: WebSocketLike } };
declare const WebSocketRequestResponsePair: { new (request: string, response: string): unknown } | undefined;

/** Codes a host's request tries before giving up: with a few thousand open rooms among 22 billion
 * codes, the second is almost never needed. */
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

function roomOf(env: Env, code: string): Stub {
  return env.ROOMS.get(env.ROOMS.idFromName(code));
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

/** What this server can do (GET /v1/info): rooms found by code, and the STUN servers players use.
 * Paused or not set up, it offers nothing, so a game too old to know the switch stops too. */
export function info(env: Env): {
  type: "info"; protocol: string; features: string[]; code_length: number; stun: string[]; status: "on" | "paused";
  min_build?: number; notice?: string;
} {
  const features = env.ADDRESS_SECRET && !paused(env) ? ["codes", "mesh"] : [];
  const answer: ReturnType<typeof info> = {
    type: "info", protocol: PROTOCOL, features, code_length: CODE_LENGTH, stun: stunServers(env.STUN),
    status: paused(env) ? "paused" : "on",
  };
  if (minBuild(env)) answer.min_build = minBuild(env);
  if (noticeOf(env)) answer.notice = noticeOf(env);
  return answer;
}

/** A room as a player with its code sees it (GET /v1/rooms/<code>?compat=): {type: "room", room}, or
 * {type: "error", reason}. Limited per address like joining, so codes cannot be tried quickly. */
async function lookUp(request: Request, url: URL, text: string, env: Env): Promise<Response> {
  const answer = (value: object, status: number) =>
    wantsSocket(request) ? snapshot(JSON.stringify(value), "snapshot")
      : Response.json(value, { status, headers: NO_STORE });
  const refuse = (reason: ErrorReason, status: number) => answer({ type: "error", reason }, status);
  const compat = url.searchParams.get("compat") ?? "";
  if (!validCompat(compat)) return refuse("bad-request", 400);
  const stop = gate(request, env);
  if (stop) return refuse(stop, 503);
  const address = await callerKey(request, env);
  if (!address) return refuse("unavailable", 503);
  if (!(await allowed(env.LOOKUP_LIMIT, address))) return refuse("limit", 429);
  const code = roomCodeOf(text);
  if (!code) return refuse("no-room", 404);
  const response = await roomOf(env, code).fetch(new Request(`https://room/peek?${new URLSearchParams({ compat })}`));
  const body = await response.json() as object;
  return answer(body, response.status);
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
  const addr = url.searchParams.get("addr");
  if (!validName(name)) return refused("bad-name");
  if (!validCompat(compat) || !validMode(mode) || seats === null || !validStandIn(addr)) return refused("bad-request");
  // the code this host had last, asked for again (room.ts REOPEN_MS): granted to the same guest only,
  // else the host gets a new code as ever
  const again = roomCodeOf(url.searchParams.get("reopen") ?? "");
  for (let attempt = again ? -1 : 0; attempt < HOST_ATTEMPTS; attempt++) {
    const code = attempt < 0 && again ? again : newRoomCode();
    const query = new URLSearchParams({ code, name, compat, mode, seats: String(seats), address, guest, addr });
    if (attempt < 0) query.set("reopen", "1");
    const response = await roomOf(env, code).fetch(new Request(`https://room/host?${query}`, request));
    if (response.status !== 409) return response;
  }
  return refused("unavailable");
}

async function join(request: Request, url: URL, text: string, env: Env): Promise<Response> {
  const stop = gate(request, env);
  if (stop) return refused(stop);
  const address = await callerKey(request, env);
  if (!address) return refused("unavailable");
  if (!(await allowed(env.JOIN_LIMIT, address))) return refused("limit");
  const guest = await callerGuest(request, env);
  if (!guest) return refused("bad-request");
  const code = roomCodeOf(text);
  if (!code) return refused("no-room");
  const name = url.searchParams.get("name") ?? "";
  const compat = url.searchParams.get("compat") ?? "";
  const addr = url.searchParams.get("addr");
  if (!validName(name)) return refused("bad-name");
  if (!validCompat(compat) || !validStandIn(addr)) return refused("bad-request");
  const query = new URLSearchParams({ name, compat, address, guest, addr });
  return roomOf(env, code).fetch(new Request(`https://room/join?${query}`, request));
}

export default {
  async fetch(request: Request, env: Env): Promise<Response> {
    const url = new URL(request.url);
    if (url.pathname === `/${PROTOCOL}/info`) {
      const text = JSON.stringify(info(env));
      if (wantsSocket(request)) return snapshot(text, "info");
      return new Response(text, { headers: { "Content-Type": "application/json", ...NO_STORE } });
    }
    const room = new RegExp(`^/${PROTOCOL}/rooms/([^/]{1,32})$`).exec(url.pathname);
    if (request.method === "GET" && room) return lookUp(request, url, decodeURIComponent(room[1]), env);
    if (!wantsSocket(request)) return new Response("Online Play's signalling server speaks WebSocket.\n", { status: 426 });
    if (url.pathname === `/${PROTOCOL}/host`) return host(request, url, env);
    const joining = new RegExp(`^/${PROTOCOL}/join/([^/]{1,32})$`).exec(url.pathname);
    if (joining) return join(request, url, decodeURIComponent(joining[1]), env);
    return new Response("Not found.\n", { status: 404 });
  },
};

/** One room (room.ts) on a Durable Object, its sockets kept across hibernation. */
export class RoomObject {
  #env: Env;
  #room: Room;

  constructor(ctx: DurableObjectStateLike, env: Env) {
    this.#env = env;
    // A game's keep-alive ("ping") is answered without waking the object.
    if (ctx.setWebSocketAutoResponse && typeof WebSocketRequestResponsePair !== "undefined") {
      ctx.setWebSocketAutoResponse(new WebSocketRequestResponsePair("ping", "pong"));
    }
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
      allowLoopback: env.LOCAL_TEST_LOOPBACK === "allow",
    };
    this.#room = new Room(state, env.NOW ?? Date.now);
  }

  async fetch(request: Request): Promise<Response> {
    const url = new URL(request.url);
    const asked = url.searchParams;
    if (url.pathname === "/peek") {
      const view = await this.#room.peek(asked.get("compat") ?? "");
      if (typeof view === "string") {
        return Response.json({ type: "error", reason: view }, { status: view === "no-room" ? 404 : 409 });
      }
      return Response.json({ type: "room", room: view });
    }
    const pair = new WebSocketPair();
    if (url.pathname === "/host") {
      const opened = await this.#room.host(pair[1], {
        code: asked.get("code") ?? "",
        name: asked.get("name") ?? "",
        compat: asked.get("compat") ?? "",
        mode: asked.get("mode") ?? "",
        seats: Number(asked.get("seats")),
        address: asked.get("address") ?? "",
        guest: asked.get("guest") ?? "",
        addr: asked.get("addr") ?? "",
        reopen: asked.get("reopen") === "1",
      });
      if (!opened) return new Response(null, { status: 409 });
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
        address: asked.get("address") ?? "",
        guest,
        addr,
      });
    }
    return upgraded(pair[0]);
  }

  async webSocketMessage(socket: WebSocketLike, message: string | ArrayBuffer): Promise<void> {
    // Paused (a changed variable restarts every room, closing their sockets): a room still talking
    // closes, and its members hear why.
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
