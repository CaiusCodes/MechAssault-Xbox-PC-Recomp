// One game's room: its host and up to seven others, all connected to each other (a full mesh, as
// MechAssault's System Link sends every PC's state to every other PC). Adapted from DW Engine's
// apps/versus-signal/src/room.ts and seats.ts (MIT, LICENSE-DW-ENGINE): the Durable Object holds the
// sockets across hibernation and passes the WebRTC messages that connect the members. Changed:
//
// - Every member pairs with every other: a newcomer offers to each member already in.
// - Invitation only (j, 2026-12-10): a room is named by its code (ids.ts) and never listed. A player
//   who has the code may look at it (peek: its host's game announcement and its seats, never an
//   address) and ask to join.
// - The sockets stay open for the whole game (hibernated, so they cost nothing while quiet): the room
//   knows who is in, and a member's messages reach only the others in the same room.
// - The room takes nobody once its host's game stops taking players (the host's game says so:
//   "state"), and a closed room keeps its code for CLOSED_KEPT_MS, so an old invitation never leads
//   into someone else's new game.
// - Nothing the players send each other passes through it (no relay, j 2026-12-10).
import { validMemberTag } from "./ids.ts";
import { type Beacon, BEACON_SPACING_MS, MAX_MESSAGE, SIGNAL_BUDGET, SIGNAL_WINDOW_MS, validBeacon } from "./limits.ts";
import { parseSignal, withoutNeverPeers } from "./sdp.ts";

/** A room in the lobby closes after this; a game under way after PLAYING_LIFETIME_MS. */
export const LOBBY_LIFETIME_MS = 3 * 60 * 60 * 1000;
export const PLAYING_LIFETIME_MS = 8 * 60 * 60 * 1000;
/** How often a room checks it still has players and time left (its alarm). */
export const ROOM_BEAT_MS = 10 * 60 * 1000;
/** How long a closed room's code stays taken, answering "closed" to anyone who still has it. */
export const CLOSED_KEPT_MS = 6 * 60 * 60 * 1000;
/** How long the host of a closed room may open it again under the same code (j 2026-12-15: after a
 * match MechAssault restarts itself, which closes the room; the host's next game keeps its code, so
 * the players it invited type the same one). Only the same guest (its key) may, so an old
 * invitation still never leads into someone else's game. */
export const REOPEN_MS = 15 * 60 * 1000;

export interface Socket {
  send(data: string): void;
  close(code?: number, reason?: string): void;
}

export type ErrorReason =
  | "no-room" | "closed" | "full" | "started" | "version" | "limit" | "bad-name" | "bad-request" | "expired"
  | "replaced" | "unavailable" | "taken" | "paused" | "update";

/** What the room needs of its Durable Object (worker.ts) or of the tests' fakes. */
export interface RoomState {
  accept(socket: Socket, tag: string): void;
  socket(tag: string): Socket | undefined;
  sockets(): Socket[];
  tagOf(socket: Socket): string | null;
  get(key: string): Promise<unknown>;
  put(key: string, value: unknown): Promise<void>;
  clear(): Promise<void>;
  setAlarm(at: number): Promise<void>;
  /** Passes members' 127.0.0.0/8 candidates: the local tests only (LOCAL_TEST_LOOPBACK). */
  allowLoopback?: boolean;
}

interface Member {
  name: string;
  /** The address's key (limits.ts addressKey). Never sent to anyone. */
  address: string;
  /** The player's guest id (limits.ts guestId): one seat each, taken back on a rejoin. Never sent to
   * the other players. */
  guest: string;
  /** Its stand-in address (limits.ts validStandIn), which the others' games see for it. */
  addr: string;
  joinedAt: number;
}

interface RoomRecord {
  code: string;
  compat: string;
  mode: string;
  seats: number;
  createdAt: number;
  /** "playing" once the host's game takes no more players (its Staging is over), back to "lobby" when
   * it takes them again. */
  phase: "lobby" | "playing";
  next: number;
  members: Record<string, Member>;
  /** The host's game announcement, and when the room last took one. */
  beacon?: Beacon | null;
  beaconAt?: number;
}

/** What is left of a closed room: its code stays taken until `until`; its host (guest id) may open it
 * again until `reopenUntil`. */
interface ClosedRecord {
  until: number;
  host?: string;
  reopenUntil?: number;
}

/** What a player who has the code may see of the room (GET /v1/rooms/<code>): no address but the
 * host's stand-in, no name, nothing about the other members. */
export interface RoomView {
  id: string;
  addr: string;
  players: number;
  capacity: number;
  beacon: Beacon | null;
}

export interface HostOptions {
  code: string;
  compat: string;
  mode: string;
  name: string;
  seats: number;
  address: string;
  guest: string;
  addr: string;
  /** The host asks for this code again (it hosted it last): granted to the same guest only. */
  reopen?: boolean;
}

export interface JoinOptions {
  compat: string;
  name: string;
  address: string;
  guest: string;
  addr: string;
}

function trySend(socket: Socket | undefined, value: object): void {
  try {
    socket?.send(JSON.stringify(value));
  } catch {
    // Gone: nothing to tell it.
  }
}

function tryClose(socket: Socket | undefined, reason: string): void {
  try {
    socket?.close(1000, reason);
  } catch {
    // Already closed.
  }
}

export function reject(socket: Socket, reason: ErrorReason): void {
  trySend(socket, { type: "error", reason });
  tryClose(socket, reason);
}

export class Room {
  #state: RoomState;
  #now: () => number;
  /** Signals each member sent in its current window: in memory only, so counting costs no storage
   * write (a hibernation forgets it, which only restarts a window). */
  #budget = new Map<string, { count: number; since: number }>();

  constructor(state: RoomState, now: () => number = Date.now) {
    this.#state = state;
    this.#now = now;
  }

  async #load(): Promise<RoomRecord | null> {
    return ((await this.#state.get("room")) as RoomRecord | undefined) ?? null;
  }

  async #closed(): Promise<ClosedRecord | null> {
    return ((await this.#state.get("closed")) as ClosedRecord | undefined) ?? null;
  }

  async #save(room: RoomRecord): Promise<void> {
    await this.#state.put("room", room);
  }

  /** A host opens the room under its code: true, or false when the code is taken (open, or closed
   * too recently), and the worker picks another. */
  async host(socket: Socket, options: HostOptions): Promise<boolean> {
    const now = this.#now();
    const open = await this.#load();
    const closed = await this.#closed();
    if (options.reopen && options.guest) {
      // the same host back (its game restarted after a match): its old room, if still open, ends now
      const same = open ? open.members.m1?.guest === options.guest
        : closed !== null && closed.host === options.guest && now < (closed.reopenUntil ?? 0);
      if (!same) return false;
      if (open) await this.close("closed");
      await this.#state.clear();
    } else if (open || closed) {
      return false;
    }
    const room: RoomRecord = {
      code: options.code,
      compat: options.compat,
      mode: options.mode,
      seats: options.seats,
      createdAt: now,
      phase: "lobby",
      next: 2,
      members: {
        m1: { name: options.name, address: options.address, guest: options.guest, addr: options.addr, joinedAt: now },
      },
    };
    await this.#save(room);
    await this.#state.setAlarm(now + ROOM_BEAT_MS);
    this.#state.accept(socket, "m1");
    trySend(socket, { type: "hosted", room: room.code, you: "m1", seats: room.seats });
    return true;
  }

  /** Why a newcomer of this compatibility key would not get in now, or null. */
  async #refusal(room: RoomRecord | null, compat: string): Promise<ErrorReason | null> {
    if (!room) return (await this.#closed()) ? "closed" : "no-room";
    if (room.compat !== compat) return "version";
    if (room.phase === "playing") return "started";
    if (Object.keys(room.members).length >= room.seats) return "full";
    return null;
  }

  /** The room as a player with its code sees it, or why it would not take them. */
  async peek(compat: string): Promise<RoomView | ErrorReason> {
    const room = await this.#load();
    const refusal = await this.#refusal(room, compat);
    if (refusal || !room) return refusal ?? "no-room";
    return {
      id: room.code,
      addr: room.members.m1?.addr ?? "",
      players: Object.keys(room.members).length,
      capacity: room.seats,
      beacon: room.beacon ?? null,
    };
  }

  /** Whether a member would get in now; a socket that would not is accepted only to hear why. A
   * player already in (the same guest) is let in to take their seat back, even once the game is
   * under way, except the host, whose game ends when they leave. */
  async admits(compat: string, guest: string, addr: string): Promise<ErrorReason | null> {
    const room = await this.#load();
    if (!room) return (await this.#closed()) ? "closed" : "no-room";
    if (room.compat !== compat) return "version";
    const seat = this.#seatOf(room, guest);
    if (seat === "m1") return "bad-request";
    if (Object.entries(room.members).some(([tag, member]) => tag !== seat && member.addr === addr)) return "taken";
    if (seat) return null;
    return this.#refusal(room, compat);
  }

  #seatOf(room: RoomRecord, guest: string): string | null {
    if (!guest) return null;
    return Object.entries(room.members).find(([, member]) => member.guest === guest)?.[0] ?? null;
  }

  async join(socket: Socket, options: JoinOptions): Promise<void> {
    const refusal = await this.admits(options.compat, options.guest, options.addr);
    let room = await this.#load();
    if (refusal || !room) {
      reject(socket, refusal ?? "no-room");
      return;
    }
    // The same player again (their game dropped and came back): the old seat goes first, so no
    // ghost holds it. The others see that member leave and this one come in.
    const old = this.#seatOf(room, options.guest);
    if (old) {
      const stale = this.#state.socket(old);
      await this.#leave(room, old);
      if (stale) reject(stale, "replaced");
      room = (await this.#load())!;
    }
    const tag = `m${room.next++}`;
    const others = Object.entries(room.members);
    room.members[tag] = {
      name: options.name, address: options.address, guest: options.guest, addr: options.addr, joinedAt: this.#now(),
    };
    await this.#save(room);
    this.#state.accept(socket, tag);
    trySend(socket, {
      type: "welcome",
      room: room.code,
      you: tag,
      host: "m1",
      seats: room.seats,
      members: others.map(([id, member]) => ({ id, name: member.name, addr: member.addr })),
    });
    for (const [id] of others) {
      trySend(this.#state.socket(id), { type: "member", id: tag, name: options.name, addr: options.addr });
    }
  }

  #spend(tag: string): boolean {
    const now = this.#now();
    const budget = this.#budget.get(tag);
    if (!budget || now - budget.since >= SIGNAL_WINDOW_MS) {
      this.#budget.set(tag, { count: 1, since: now });
      return true;
    }
    budget.count++;
    return budget.count <= SIGNAL_BUDGET;
  }

  async message(socket: Socket, message: string | ArrayBuffer): Promise<void> {
    if (typeof message !== "string" || message.length > MAX_MESSAGE) return;
    const tag = this.#state.tagOf(socket);
    if (!tag) return;
    let parsed: Record<string, unknown>;
    try {
      const value = JSON.parse(message);
      if (typeof value !== "object" || value === null) return;
      parsed = value as Record<string, unknown>;
    } catch {
      return;
    }
    const room = await this.#load();
    const member = room?.members[tag];
    if (!room || !member) return;

    if (parsed.type === "signal") {
      const to = parsed.to;
      if (!validMemberTag(to) || to === tag || !room.members[to]) return;
      if (!this.#spend(tag)) return;
      const signal = parseSignal(parsed.data);
      if (!signal) return;
      const data = withoutNeverPeers(signal, this.#state.allowLoopback);
      if (data) trySend(this.#state.socket(to), { type: "signal", from: tag, data });
    } else if (parsed.type === "state" && tag === "m1") {
      // The host's game takes players (its Staging) or not (a match under way).
      const { phase } = parsed;
      if (phase !== "lobby" && phase !== "playing") return;
      if (room.phase === phase) return;
      room.phase = phase;
      await this.#save(room);
    } else if (parsed.type === "beacon" && tag === "m1") {
      // The host's game announcement, for players who look the room up: at most one each BEACON_SPACING_MS.
      const beacon = { port: parsed.port, data: parsed.data };
      if (!validBeacon(beacon)) return;
      const now = this.#now();
      if (now - (room.beaconAt ?? 0) < BEACON_SPACING_MS) {
        trySend(socket, { type: "beacon", error: "too-soon" });
        return;
      }
      room.beacon = beacon;
      room.beaconAt = now;
      await this.#save(room);
    }
  }

  /** A member is out: the others hear it. */
  async #leave(room: RoomRecord, tag: string): Promise<void> {
    delete room.members[tag];
    this.#budget.delete(tag);
    await this.#save(room);
    for (const id of Object.keys(room.members)) trySend(this.#state.socket(id), { type: "left", id: tag });
  }

  async closed(socket: Socket): Promise<void> {
    const tag = this.#state.tagOf(socket);
    const room = await this.#load();
    if (!tag || !room || !room.members[tag]) return;
    // The host leaving ends the game (MechAssault has no host migration), and its code.
    if (tag === "m1") {
      await this.close("closed", socket);
      return;
    }
    await this.#leave(room, tag);
  }

  /** Closes the room: everyone hears why, and its code stays taken for CLOSED_KEPT_MS. */
  async close(reason: ErrorReason, except?: Socket): Promise<void> {
    for (const socket of this.#state.sockets()) if (socket !== except) reject(socket, reason);
    const room = await this.#load();
    if (!room) return;
    const now = this.#now();
    const until = now + CLOSED_KEPT_MS;
    await this.#state.clear();
    const record: ClosedRecord = { until };
    // the host may open it again for a while, unless the server closed it for its age or its switch
    if (reason === "closed" && room.members.m1?.guest) {
      record.host = room.members.m1.guest;
      record.reopenUntil = now + REOPEN_MS;
    }
    await this.#state.put("closed", record);
    await this.#state.setAlarm(until);
  }

  /** The room's beat: closes when its time is up or nobody is left; a closed room's code is freed. */
  async alarm(): Promise<void> {
    const now = this.#now();
    const room = await this.#load();
    if (!room) {
      const closed = await this.#closed();
      if (closed && now >= closed.until) await this.#state.clear();
      else if (closed) await this.#state.setAlarm(closed.until);
      return;
    }
    const lifetime = room.phase === "playing" ? PLAYING_LIFETIME_MS : LOBBY_LIFETIME_MS;
    if (this.#state.sockets().length === 0 || now - room.createdAt >= lifetime) {
      await this.close("expired");
      return;
    }
    await this.#state.setAlarm(now + ROOM_BEAT_MS);
  }
}
