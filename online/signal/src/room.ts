// One game's room: its host and up to seven others, all connected to each other (a full mesh, as
// MechAssault's System Link sends every PC's state to every other PC). Adapted from DW Engine's
// apps/versus-signal/src/room.ts and seats.ts (MIT, LICENSE-DW-ENGINE): the Durable Object holds the
// sockets across hibernation, the room relays WebRTC messages and keeps its listing. Changed:
//
// - Every member pairs with every other: a newcomer offers to each member already in.
// - The sockets stay open for the whole game (hibernated, so they cost nothing while quiet): the room
//   knows who is in, hands relay credentials only to them, revokes them when they leave, and passes
//   the re-dial that renews them.
// - A Private member's messages lose every address but the relay's (sdp.ts).
// - Public games only for now (j, 2026-12-09): every room is listed.
// - With WS_RELAY on (wsrelay.ts, a local proof of concept), a pair with a Private member talks through
//   the room's own sockets instead of WebRTC: the room refuses their signals and issues no TURN
//   credentials, and passes their binary frames.
import { type DirectoryEntry, ROOM_REFRESH_MS } from "./directory.ts";
import { validMemberTag } from "./ids.ts";
import {
  type Beacon, BEACON_SPACING_MS, MAX_MESSAGE, type Privacy, SIGNAL_BUDGET, SIGNAL_WINDOW_MS, validBeacon,
} from "./limits.ts";
import type { IceServer, IssueResult } from "./relay.ts";
import { forPrivate, parseSignal, withoutNeverPeers } from "./sdp.ts";
import {
  buildFrame, memberNumber, parseFrame, RELAY_AFTER_FULL, RELAY_REPORT_EVERY, RelayAllowance, type RelayEntry,
} from "./wsrelay.ts";

/** A room in the lobby closes after this; a game under way after PLAYING_LIFETIME_MS. */
export const LOBBY_LIFETIME_MS = 3 * 60 * 60 * 1000;
export const PLAYING_LIFETIME_MS = 8 * 60 * 60 * 1000;
/** A member may ask for fresh relay credentials once its own expire within this... */
export const RENEW_WINDOW_MS = 10 * 60 * 1000;
/** ...and at most once in this long. */
export const RENEW_SPACING_MS = 30 * 1000;

export interface Socket {
  send(data: string | Uint8Array): void;
  close(code?: number, reason?: string): void;
}

export type ErrorReason =
  | "no-room" | "full" | "version" | "limit" | "bad-name" | "bad-request" | "closed" | "expired" | "kicked"
  | "replaced" | "unavailable" | "taken" | "paused" | "update" | "flood" | "relay-full";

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
  /** Lists, updates or (null) removes the game in the public list. */
  publish(id: string, entry: DirectoryEntry | null): Promise<"listed" | "refused">;
  /** The relay ledger (relay.ts); absent: no relay. */
  issue?(room: string, member: string, address: string): Promise<IssueResult>;
  revoke?(room: string, member?: string): Promise<void>;
  /** The room's own relay (wsrelay.ts): counts frames against the account's daily relay budget and
   * says whether any is left. Absent: the room's relay is off. */
  relayed?(frames: number): Promise<boolean>;
  /** Passes Direct members' 127.0.0.0/8 candidates: the local tests only (LOCAL_TEST_LOOPBACK). */
  allowLoopback?: boolean;
}

interface Member {
  name: string;
  privacy: Privacy;
  /** The address's key (limits.ts addressKey), for the relay's limits. */
  address: string;
  /** The player's guest id (limits.ts guestId): one seat each, taken back on a rejoin. Never sent to
   * the other players. */
  guest: string;
  /** Its stand-in address (limits.ts validStandIn), which the others' games see for it. */
  addr: string;
  /** Its public key for the room's relay (net/relay_seal.h), "" for none: the others seal what they
   * send it through the room with it. */
  key?: string;
  joinedAt: number;
  relayUntil?: number;
  relayAskedAt?: number;
}

interface RoomRecord {
  id: string;
  compat: string;
  mode: string;
  hostName: string;
  seats: number;
  createdAt: number;
  phase: "lobby" | "playing";
  open: boolean;
  next: number;
  members: Record<string, Member>;
  /** The host's game announcement, and when the room last took one. */
  beacon?: Beacon | null;
  beaconAt?: number;
}

export interface HostOptions {
  id: string;
  compat: string;
  mode: string;
  name: string;
  seats: number;
  privacy: Privacy;
  address: string;
  guest: string;
  addr: string;
  key?: string;
}

export interface JoinOptions {
  compat: string;
  name: string;
  privacy: Privacy;
  address: string;
  guest: string;
  addr: string;
  key?: string;
}

function text(value: object): string {
  return JSON.stringify(value);
}

function trySend(socket: Socket | undefined, value: object): void {
  try {
    socket?.send(text(value));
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
  /** The record as last loaded or saved, so the relay reads no storage per frame. */
  #cache: RoomRecord | null = null;
  /** The relay's use by each member this second, its frames since the last report, whether the
   * account's relay budget is spent (null: not asked since the object woke), and the frames each
   * member sent after it heard so. */
  #allowances = new Map<string, RelayAllowance>();
  #frames = 0;
  #full: boolean | null = null;
  #afterFull = new Map<string, number>();

  constructor(state: RoomState, now: () => number = Date.now) {
    this.#state = state;
    this.#now = now;
  }

  get #wsRelay(): boolean {
    return this.#state.relayed !== undefined;
  }

  /** Whether two members talk through the room's relay: with it on, when either is Private. */
  #relayedPair(a: Member, b: Member): boolean {
    return this.#wsRelay && (a.privacy === "private" || b.privacy === "private");
  }

  async #load(): Promise<RoomRecord | null> {
    this.#cache = ((await this.#state.get("room")) as RoomRecord | undefined) ?? null;
    return this.#cache;
  }

  async #save(room: RoomRecord): Promise<void> {
    await this.#state.put("room", room);
    this.#cache = room;
  }

  #entry(room: RoomRecord): DirectoryEntry {
    return {
      id: room.id,
      compat: room.compat,
      mode: room.mode,
      hostName: room.hostName,
      players: Object.keys(room.members).length,
      capacity: room.seats,
      phase: room.phase,
      open: room.open,
      createdAt: room.createdAt,
      updatedAt: this.#now(),
      addressKey: room.members.m1?.address ?? "",
      addr: room.members.m1?.addr ?? "",
      beacon: room.beacon ?? null,
    };
  }

  /** A host opens the room: true, false when the id is taken (the worker picks another), or "limit"
   * when the list refused it (the room is forgotten, the socket untouched). */
  async host(socket: Socket, options: HostOptions): Promise<boolean | "limit"> {
    if (await this.#load()) return false;
    const now = this.#now();
    const room: RoomRecord = {
      id: options.id,
      compat: options.compat,
      mode: options.mode,
      hostName: options.name,
      seats: options.seats,
      createdAt: now,
      phase: "lobby",
      open: true,
      next: 2,
      members: {
        m1: {
          name: options.name, privacy: options.privacy, address: options.address, guest: options.guest,
          addr: options.addr, key: options.key ?? "", joinedAt: now,
        },
      },
    };
    if ((await this.#state.publish(room.id, this.#entry(room))) === "refused") return "limit";
    await this.#save(room);
    await this.#state.setAlarm(now + ROOM_REFRESH_MS);
    this.#state.accept(socket, "m1");
    trySend(socket, { type: "hosted", room: room.id, you: "m1", seats: room.seats });
    return true;
  }

  /** Whether a member would get in now; a socket that would not is accepted only to hear why. A
   * player already in (the same guest) is let in to take their seat back, except the host, whose
   * game ends when they leave. */
  async admits(compat: string, guest: string, addr: string): Promise<ErrorReason | null> {
    const room = await this.#load();
    if (!room) return "no-room";
    if (room.compat !== compat) return "version";
    const seat = this.#seatOf(room, guest);
    if (seat === "m1") return "bad-request";
    if (Object.entries(room.members).some(([tag, member]) => tag !== seat && member.addr === addr)) return "taken";
    if (seat) return null;
    if (Object.keys(room.members).length >= room.seats) return "full";
    if (room.phase === "playing" && !room.open) return "full";
    return null;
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
      name: options.name, privacy: options.privacy, address: options.address, guest: options.guest, addr: options.addr,
      key: options.key ?? "", joinedAt: this.#now(),
    };
    await this.#save(room);
    this.#state.accept(socket, tag);
    const me = room.members[tag];
    // With the room's relay on, each member hears how it reaches each other: "relay" (through the
    // room, no WebRTC) or "direct".
    const via = (other: Member) => {
      if (!this.#wsRelay) return {};
      const relayed = this.#relayedPair(me, other);
      return relayed ? { via: "relay", key: other.key ?? "" } : { via: "direct" };
    };
    const viaMe = (other: Member) => {
      if (!this.#wsRelay) return {};
      const relayed = this.#relayedPair(me, other);
      return relayed ? { via: "relay", key: me.key ?? "" } : { via: "direct" };
    };
    trySend(socket, {
      type: "welcome",
      room: room.id,
      you: tag,
      host: "m1",
      seats: room.seats,
      members: others.map(([id, member]) => ({ id, name: member.name, addr: member.addr, ...via(member) })),
    });
    for (const [id, member] of others) {
      trySend(this.#state.socket(id), { type: "member", id: tag, name: options.name, addr: options.addr, ...viaMe(member) });
    }
    await this.#state.publish(room.id, this.#entry(room));
    // Relay credentials for every Private member who now has someone to connect to and none yet
    // (TURN; with the room's own relay on, a Private member needs none).
    if (this.#wsRelay) return;
    const now = this.#now();
    for (const [id, member] of Object.entries(room.members)) {
      if (member.privacy === "private" && (member.relayUntil ?? 0) - now < RENEW_WINDOW_MS) await this.#issue(id);
    }
  }

  /** Fresh relay credentials for one member, sent to it alone; a member who left meanwhile gets
   * them revoked at once. */
  async #issue(tag: string): Promise<void> {
    if (!this.#state.issue) {
      trySend(this.#state.socket(tag), { type: "relay", error: "off" });
      return;
    }
    let room = await this.#load();
    const member = room?.members[tag];
    if (!room || !member) return;
    member.relayAskedAt = this.#now();
    await this.#save(room);
    const id = room.id;
    // Other messages may come in while the ledger answers: the member may be gone after.
    const result = await this.#state.issue(id, tag, member.address);
    room = await this.#load();
    const still = room?.members[tag];
    if (!room || !still) {
      if ("iceServers" in result) await this.#state.revoke?.(id, tag);
      return;
    }
    if ("error" in result) {
      trySend(this.#state.socket(tag), { type: "relay", error: result.error });
      return;
    }
    still.relayUntil = result.expiresAt;
    await this.#save(room);
    const relay: { type: string; iceServers: IceServer[]; expiresAt: number } = {
      type: "relay",
      iceServers: result.iceServers,
      expiresAt: result.expiresAt,
    };
    trySend(this.#state.socket(tag), relay);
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
    if (typeof message !== "string") {
      await this.#relay(socket, message);
      return;
    }
    if (message.length > MAX_MESSAGE) return;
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
      // A pair that talks through the room runs no WebRTC: a Private member's game never gathers or
      // hears an address.
      if (this.#relayedPair(member, room.members[to])) return;
      if (!this.#spend(tag)) return;
      const signal = parseSignal(parsed.data);
      if (!signal) return;
      const data = member.privacy === "private" ? forPrivate(signal) : withoutNeverPeers(signal, this.#state.allowLoopback);
      if (data) trySend(this.#state.socket(to), { type: "signal", from: tag, data });
    } else if (parsed.type === "relay") {
      if (this.#wsRelay) return;
      const now = this.#now();
      const alone = Object.keys(room.members).length < 2;
      if (member.privacy !== "private" || alone || (member.relayUntil ?? 0) - now >= RENEW_WINDOW_MS ||
        now - (member.relayAskedAt ?? 0) < RENEW_SPACING_MS) {
        trySend(socket, { type: "relay", error: "not-now" });
        return;
      }
      await this.#issue(tag);
    } else if (parsed.type === "state" && tag === "m1") {
      const { phase, open } = parsed;
      if ((phase !== "lobby" && phase !== "playing") || (open !== undefined && typeof open !== "boolean")) return;
      room.phase = phase;
      room.open = open ?? true;
      await this.#save(room);
      await this.#state.publish(room.id, this.#entry(room));
    } else if (parsed.type === "beacon" && tag === "m1") {
      // The host's game announcement, for the list: at most one each BEACON_SPACING_MS.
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
      await this.#state.publish(room.id, this.#entry(room));
    } else if (parsed.type === "kick" && tag === "m1") {
      const target = parsed.id;
      if (!validMemberTag(target) || target === "m1" || !room.members[target]) return;
      const kicked = this.#state.socket(target);
      await this.#leave(room, target);
      if (kicked) reject(kicked, "kicked");
    }
  }

  /** A binary frame from a member: its datagrams to the members it may reach through the room, one frame
   * to each, stamped with the sender's own number. Anything else is dropped; a flood, or frames past
   * the day's relay budget after the member heard of it, cut the member off. */
  async #relay(socket: Socket, frame: ArrayBuffer | Uint8Array): Promise<void> {
    if (!this.#wsRelay) return;
    const tag = this.#state.tagOf(socket);
    const room = this.#cache ?? (await this.#load());
    const sender = tag ? room?.members[tag] : undefined;
    const from = tag ? memberNumber(tag) : null;
    if (!tag || !room || !sender || from === null) return;
    let allowance = this.#allowances.get(tag);
    if (!allowance) this.#allowances.set(tag, (allowance = new RelayAllowance()));
    if (allowance.frame(this.#now()) === "cut") {
      await this.#leave(room, tag);
      reject(socket, "flood");
      return;
    }
    if (this.#full === null) {
      this.#full = !(await this.#state.relayed!(0));
      if (this.#full) this.#tellFull();
    }
    if (this.#full) {
      // every member heard: one that keeps sending is cut off
      const after = (this.#afterFull.get(tag) ?? 0) + 1;
      this.#afterFull.set(tag, after);
      if (after > RELAY_AFTER_FULL) {
        await this.#leave(room, tag);
        reject(socket, "relay-full");
      }
      return;
    }
    if (++this.#frames >= RELAY_REPORT_EVERY) {
      const frames = this.#frames;
      this.#frames = 0; // frames that come in while the directory answers count toward the next report
      this.#full = !(await this.#state.relayed!(frames));
      if (this.#full) {
        this.#tellFull();
        return;
      }
    }
    const entries = parseFrame(frame);
    if (!entries) return;
    const out = new Map<string, RelayEntry[]>();
    for (const entry of entries) {
      const to = `m${entry.member}`;
      const receiver = room.members[to];
      if (to === tag || !receiver || !this.#relayedPair(sender, receiver)) continue;
      if (!allowance.datagram(entry.data.length)) continue;
      const list = out.get(to) ?? [];
      list.push({ member: from, data: entry.data });
      out.set(to, list);
    }
    for (const [to, list] of out) {
      try {
        this.#state.socket(to)?.send(buildFrame(list));
      } catch {
        // Gone: its close takes it out.
      }
    }
  }

  #tellFull(): void {
    for (const s of this.#state.sockets()) trySend(s, { type: "relay", state: "full" });
  }

  /** A member is out: the others hear it, its relay credentials are revoked. */
  async #leave(room: RoomRecord, tag: string): Promise<void> {
    delete room.members[tag];
    this.#budget.delete(tag);
    this.#allowances.delete(tag);
    this.#afterFull.delete(tag);
    await this.#save(room);
    for (const id of Object.keys(room.members)) trySend(this.#state.socket(id), { type: "left", id: tag });
    await this.#state.revoke?.(room.id, tag);
    await this.#state.publish(room.id, this.#entry(room));
  }

  async closed(socket: Socket): Promise<void> {
    const tag = this.#state.tagOf(socket);
    const room = await this.#load();
    if (!tag || !room || !room.members[tag]) return;
    // The host leaving ends the game (MechAssault has no host migration).
    if (tag === "m1") {
      await this.close("closed", socket);
      return;
    }
    await this.#leave(room, tag);
  }

  /** Closes the room: everyone hears why, every credential is revoked, the listing goes. */
  async close(reason: ErrorReason, except?: Socket): Promise<void> {
    const room = await this.#load();
    for (const socket of this.#state.sockets()) if (socket !== except) reject(socket, reason);
    if (!room) return;
    await this.#state.revoke?.(room.id);
    await this.#state.publish(room.id, null);
    await this.#state.clear();
    this.#cache = null;
  }

  /** The room's beat: closes when its time is up or nobody is left, else refreshes its listing. */
  async alarm(): Promise<void> {
    const room = await this.#load();
    if (!room) return;
    const now = this.#now();
    const lifetime = room.phase === "playing" ? PLAYING_LIFETIME_MS : LOBBY_LIFETIME_MS;
    if (this.#state.sockets().length === 0 || now - room.createdAt >= lifetime) {
      await this.close("expired");
      return;
    }
    await this.#state.publish(room.id, this.#entry(room));
    await this.#state.setAlarm(now + ROOM_REFRESH_MS);
  }
}
