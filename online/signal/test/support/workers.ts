// The whole server as the game sees it, over a fake Workers runtime (WebSocketPair, 101 responses,
// Durable Objects in memory). Adapted from DW Engine's apps/versus-signal/test/support/workers.ts
// (MIT, LICENSE-DW-ENGINE). Importing this installs the fakes on globalThis.
import assert from "node:assert/strict";
import worker, { DirectoryObject, type Env, RelayObject, RoomObject } from "../../src/worker.ts";

export class FakeWs {
  sent: string[] = [];
  /** Binary messages (the room's relay frames), apart from the JSON ones. */
  frames: Uint8Array[] = [];
  closed: string | null = null;
  peer: FakeWs | null = null;
  accept(): void {}
  send(data: string | Uint8Array): void {
    if (this.closed !== null) throw new Error("send after close");
    if (typeof data === "string") this.sent.push(data);
    else this.frames.push(new Uint8Array(data));
  }
  close(_code?: number, reason?: string): void {
    this.closed = reason ?? "";
  }
}

(globalThis as Record<string, unknown>).WebSocketPair = class {
  0 = new FakeWs();
  1 = new FakeWs();
  constructor() {
    this[0].peer = this[1];
    this[1].peer = this[0];
  }
};
const NodeResponse = globalThis.Response;
// Node's Response takes no 101: an upgrade answers 200 here, keeping its client socket.
class WorkerResponse extends NodeResponse {
  webSocket: FakeWs | null = null;
  constructor(body?: BodyInit | null, init?: ResponseInit & { webSocket?: FakeWs }) {
    const upgrade = init?.status === 101;
    super(body, upgrade ? { ...init, status: 200 } : init);
    if (upgrade) {
      this.webSocket = init!.webSocket ?? null;
      Object.defineProperty(this, "status", { value: 101 });
    }
  }
}
globalThis.Response = WorkerResponse as typeof Response;

export function memoryStorage() {
  const map = new Map<string, unknown>();
  let alarm: number | null = null;
  return {
    map,
    get alarmAt() {
      return alarm;
    },
    get: async (key: string) => structuredClone(map.get(key)),
    put: async (key: string, value: unknown) => void map.set(key, structuredClone(value)),
    delete: async (key: string) => map.delete(key),
    deleteAll: async () => map.clear(),
    deleteAlarm: async () => void (alarm = null),
    getAlarm: async () => alarm,
    setAlarm: async (at: number) => void (alarm = at),
  };
}

function roomContext() {
  const tags = new Map<FakeWs, string[]>();
  return {
    tags,
    acceptWebSocket(socket: FakeWs, given: string[]) {
      tags.set(socket, given);
    },
    getWebSockets(tag?: string) {
      return [...tags].filter(([s, t]) => s.closed === null && (!tag || t.includes(tag))).map(([s]) => s);
    },
    getTags: (socket: FakeWs) => tags.get(socket) ?? [],
    storage: memoryStorage(),
  };
}

/** A Durable Object namespace that makes each object once, by name. */
function namespace<T extends { fetch(request: Request): Promise<Response> }>(make: () => T) {
  const objects = new Map<string, T>();
  return {
    objects,
    idFromName: (name: string) => name,
    get(id: unknown) {
      const name = String(id);
      if (!objects.has(name)) objects.set(name, make());
      const object = objects.get(name)!;
      return { fetch: (request: Request) => object.fetch(request) };
    },
  };
}

export function server(extra: Partial<Env> = {}) {
  const env = { ADDRESS_SECRET: "test", ...extra } as Env;
  const contexts = new Map<RoomObject, ReturnType<typeof roomContext>>();
  const rooms = namespace(() => {
    const context = roomContext();
    const object = new RoomObject(context as never, env);
    contexts.set(object, context);
    return object;
  });
  const directoryStorage = memoryStorage();
  const relayStorage = memoryStorage();
  const relays = namespace(() => new RelayObject({ storage: relayStorage }, env));
  env.ROOMS = rooms;
  env.DIRECTORY = namespace(() => new DirectoryObject({ storage: directoryStorage }, env));
  env.RELAY = relays;
  return {
    env,
    rooms,
    relayStorage,
    room: (id: string) => rooms.objects.get(id)!,
    ledger: () => relays.objects.get("relay") as RelayObject | undefined,
  };
}

export type Server = ReturnType<typeof server>;

/** A guest key as a game makes one (net/signal_client.cpp NewGuestKey). */
export function guestKey(): string {
  return Buffer.from(crypto.getRandomValues(new Uint8Array(32))).toString("base64url");
}

/** A WebSocket request to the server; what it heard, and its server side to talk on. Each call is
 * a new player unless it is given a guest key ("" sends none). */
export async function connect(env: Env, path: string, ip = "1.2.3.4", guest = guestKey()) {
  const headers: Record<string, string> = { Upgrade: "websocket", "CF-Connecting-IP": ip };
  if (guest) headers["X-Online-Guest"] = guest;
  const response = await worker.fetch(new Request(`https://signal.test${path}`, { headers }), env) as WorkerResponse;
  assert.equal(response.status, 101, `${path} upgrades`);
  const client = response.webSocket!;
  return {
    heard: () => client.peer!.sent.map((text) => JSON.parse(text)),
    last: () => JSON.parse(client.peer!.sent[client.peer!.sent.length - 1]),
    frames: () => client.peer!.frames,
    server: client.peer!,
  };
}

/** What a member sends its room (the room object's webSocketMessage). */
export async function say(s: Server, room: string, socket: FakeWs, value: object | string | Uint8Array) {
  // a binary message comes to the object as an ArrayBuffer of its own
  const message = typeof value === "string" ? value
    : value instanceof Uint8Array ? value.slice().buffer : JSON.stringify(value);
  await s.room(room).webSocketMessage(socket as never, message);
}

/** A member's socket closing (the room object's webSocketClose). */
export async function gone(s: Server, room: string, socket: FakeWs) {
  socket.closed ??= "gone";
  await s.room(room).webSocketClose(socket as never);
}

export async function list(env: Env, compat: string, ip = "1.2.3.4") {
  const response = await worker.fetch(new Request(`https://signal.test/v1/games?compat=${compat}`, {
    headers: { "CF-Connecting-IP": ip },
  }), env);
  return {
    status: response.status,
    body: await response.json() as { type?: string; games?: Record<string, unknown>[]; error?: string },
  };
}

/** Host query string for a test game. */
/** A stand-in address as a game picks one: 10.x.y.z, random. */
export function standIn(): string {
  const [b, c, d] = crypto.getRandomValues(new Uint8Array(3));
  return `10.${b}.${c}.${1 + (d % 254)}`;
}

export function hostPath(extra: Record<string, string> = {}): string {
  return `/v1/host?${new URLSearchParams({ name: "Host", compat: "mechassault-rev1", mode: "destruction", privacy: "private", addr: standIn(), ...extra })}`;
}

export function joinPath(id: string, extra: Record<string, string> = {}): string {
  return `/v1/join/${id}?${new URLSearchParams({ name: "Guest", compat: "mechassault-rev1", privacy: "private", addr: standIn(), ...extra })}`;
}
