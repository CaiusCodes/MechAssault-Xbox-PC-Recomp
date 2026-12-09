// Relay (TURN) credentials for players who chose Private Connection, and the watchdog over them.
// Adapted from DW Engine's apps/versus-signal/src/turn.ts (MIT, LICENSE-DW-ENGINE): the same Cloudflare
// TURN and analytics calls and the same "fail closed" rule (no reading, no relay). Changed:
//
// - One RelayLedger Durable Object issues every credential and remembers it, so each can be revoked.
// - A credential goes only to a Private member of a room that has someone to connect to, never at
//   room creation, and lasts RELAY_TTL_S (30 minutes); the game re-dials with fresh ones to go on.
// - Each credential has its own customIdentifier, so the analytics show what each one relayed.
// - Limits: credentials active at once, issued per day, active per address; blocked addresses.
// - A watchdog (an alarm every minute while credentials are active) revokes a credential that
//   relays far more than a game sends, revokes everything at the monthly stop, and stops issuing
//   when the analytics cannot be read.
//
// None of this is a spending cap. Cloudflare cannot cap TURN spending; this only limits how much
// can be relayed between two readings. See README.md, "What the relay can still cost".
import { newCredentialId } from "./ids.ts";

export interface IceServer {
  urls: string[];
  username: string;
  credential: string;
}

export type Fetcher = (input: string, init?: RequestInit) => Promise<Response>;

export interface RelayEnv {
  /** The relay's switch (wrangler.toml): "on" or anything else, off. Off, nothing below is used, and
   * the secrets may as well be unset. Only j turns it on (2026-12-09). */
  RELAY_SWITCH?: string;
  TURN_KEY_ID?: string;
  TURN_KEY_API_TOKEN?: string;
  TURN_ANALYTICS_TOKEN?: string;
  CLOUDFLARE_ACCOUNT_ID?: string;
  /** Relayed gigabytes a month at which every credential is revoked and none go out (default 500). */
  RELAY_STOP_GB?: string | number;
  /** A credential's lifetime in seconds (default 1800). */
  RELAY_TTL_S?: string | number;
  /** Credentials active at once, issued per UTC day, active per address. */
  RELAY_MAX_ACTIVE?: string | number;
  RELAY_MAX_DAILY?: string | number;
  RELAY_PER_ADDRESS?: string | number;
  /** What one credential may relay: RELAY_BURST_MB, plus RELAY_MB_PER_MIN for each minute it lived. */
  RELAY_BURST_MB?: string | number;
  RELAY_MB_PER_MIN?: string | number;
  /** The APIs (a local fake in tests and `wrangler dev`). */
  TURN_API?: string;
  ANALYTICS_API?: string;
  TURN_FETCH?: Fetcher;
  NOW?: () => number;
}

export const TURN_API = "https://rtc.live.cloudflare.com/v1/turn/keys";
export const ANALYTICS_API = "https://api.cloudflare.com/client/v4/graphql";
export const DEFAULTS = {
  stopGb: 500,
  ttlS: 30 * 60,
  maxActive: 64,
  maxDaily: 1500,
  perAddress: 4,
  burstMb: 20,
  mbPerMin: 3,
};
/** How long one reading of the month's usage is trusted before the analytics are asked again. */
export const USAGE_TTL_MS = 5 * 60 * 1000;
export const ANALYTICS_TIMEOUT_MS = 3000;
/** The watchdog's beat while credentials are active. */
export const WATCH_MS = 60 * 1000;
/** Missed readings in a row after which no credentials go out until one succeeds. */
export const WATCH_FAILURES_STOP = 3;
/** Missed readings in a row after which every credential is revoked: usage nobody can see is not
 * left running for the rest of a credential's lifetime. */
export const WATCH_FAILURES_REVOKE = 5;
/** How long an address that abused the relay gets none. */
export const BLOCK_MS = 24 * 60 * 60 * 1000;

function numberOf(value: string | number | undefined, fallback: number): number {
  if (value === undefined || value === "") return fallback;
  const n = Number(value);
  return Number.isFinite(n) && n >= 0 ? n : NaN;
}

export function relaySettings(env: RelayEnv) {
  return {
    stopBytes: numberOf(env.RELAY_STOP_GB, DEFAULTS.stopGb) * 1e9,
    ttlS: Math.min(numberOf(env.RELAY_TTL_S, DEFAULTS.ttlS), 48 * 60 * 60),
    maxActive: numberOf(env.RELAY_MAX_ACTIVE, DEFAULTS.maxActive),
    maxDaily: numberOf(env.RELAY_MAX_DAILY, DEFAULTS.maxDaily),
    perAddress: numberOf(env.RELAY_PER_ADDRESS, DEFAULTS.perAddress),
    burstBytes: numberOf(env.RELAY_BURST_MB, DEFAULTS.burstMb) * 1e6,
    bytesPerMin: numberOf(env.RELAY_MB_PER_MIN, DEFAULTS.mbPerMin) * 1e6,
  };
}

export function relayEnabled(env: RelayEnv): boolean {
  if (env.RELAY_SWITCH !== "on") return false;
  if (!(env.TURN_KEY_ID && env.TURN_KEY_API_TOKEN && env.TURN_ANALYTICS_TOKEN && env.CLOUDFLARE_ACCOUNT_ID)) return false;
  // A setting that is not a number turns the relay off rather than guessing.
  return Object.values(relaySettings(env)).every((value) => Number.isFinite(value));
}

/** The UTC month of `now` ("2026-12"), its first day and today, as the analytics take dates. */
export function monthOf(now: number): { month: string; start: string; end: string } {
  const today = new Date(now).toISOString().slice(0, 10);
  return { month: today.slice(0, 7), start: `${today.slice(0, 7)}-01`, end: today };
}

async function analytics(env: RelayEnv, query: string, variables: Record<string, unknown>, fetcher: Fetcher): Promise<unknown | null> {
  try {
    const response = await fetcher(env.ANALYTICS_API ?? ANALYTICS_API, {
      method: "POST",
      headers: { Authorization: `Bearer ${env.TURN_ANALYTICS_TOKEN}`, "Content-Type": "application/json" },
      body: JSON.stringify({ query, variables }),
      signal: AbortSignal.timeout(ANALYTICS_TIMEOUT_MS),
    });
    if (!response.ok) {
      console.warn(`relay analytics: ${response.status}`);
      return null;
    }
    const answer = (await response.json()) as { errors?: unknown[] | null; data?: unknown };
    if (Array.isArray(answer.errors) && answer.errors.length > 0) {
      console.warn(`relay analytics: ${JSON.stringify(answer.errors).slice(0, 300)}`);
      return null;
    }
    return answer.data ?? null;
  } catch (error) {
    console.warn(`relay analytics: ${String(error)}`);
    return null;
  }
}

function groupsOf(data: unknown): unknown[] | null {
  const accounts = (data as { viewer?: { accounts?: unknown } } | null)?.viewer?.accounts;
  if (!Array.isArray(accounts) || accounts.length !== 1) return null;
  const groups = (accounts[0] as { callsTurnUsageAdaptiveGroups?: unknown }).callsTurnUsageAdaptiveGroups;
  return Array.isArray(groups) ? groups : null;
}

const MONTH_QUERY = `query RelayMonth($accountTag: string!, $start: Date!, $end: Date!) {
  viewer {
    accounts(filter: { accountTag: $accountTag }) {
      callsTurnUsageAdaptiveGroups(filter: { date_geq: $start, date_leq: $end }, limit: 1) {
        sum { egressBytes }
      }
    }
  }
}`;

/** The account's relayed bytes this month (DW Engine's aggregate query), or null when unknown. */
export async function monthEgressBytes(env: RelayEnv, now: number, fetcher: Fetcher): Promise<number | null> {
  const { start, end } = monthOf(now);
  const groups = groupsOf(await analytics(env, MONTH_QUERY, { accountTag: env.CLOUDFLARE_ACCOUNT_ID, start, end }, fetcher));
  if (!groups) return null;
  if (groups.length === 0) return 0;
  const bytes = Number((groups[0] as { sum?: { egressBytes?: unknown } }).sum?.egressBytes);
  return Number.isFinite(bytes) && bytes >= 0 ? bytes : null;
}

const WATCH_QUERY = `query RelayWatch($accountTag: string!, $since: Time!, $until: Time!) {
  viewer {
    accounts(filter: { accountTag: $accountTag }) {
      callsTurnUsageAdaptiveGroups(filter: { datetime_geq: $since, datetime_leq: $until }, limit: 1000, orderBy: [sum_egressBytes_DESC]) {
        dimensions { customIdentifier }
        sum { egressBytes }
      }
    }
  }
}`;

/** Bytes relayed to each customIdentifier since `since`, or null when unknown. */
export async function egressByCredential(env: RelayEnv, since: number, now: number, fetcher: Fetcher): Promise<Map<string, number> | null> {
  const groups = groupsOf(await analytics(env, WATCH_QUERY, {
    accountTag: env.CLOUDFLARE_ACCOUNT_ID,
    since: new Date(since).toISOString(),
    until: new Date(now).toISOString(),
  }, fetcher));
  if (!groups) return null;
  const bytes = new Map<string, number>();
  for (const group of groups) {
    const g = group as { dimensions?: { customIdentifier?: unknown }; sum?: { egressBytes?: unknown } };
    const id = g.dimensions?.customIdentifier;
    const value = Number(g.sum?.egressBytes);
    if (typeof id === "string" && Number.isFinite(value)) bytes.set(id, (bytes.get(id) ?? 0) + value);
  }
  return bytes;
}

/** The relay servers of one answer of the TURN service: UDP TURN only (libjuice relays over UDP),
 * never port 53 (DW Engine: often blocked, and only a slow candidate). */
export function relayServers(answer: unknown): IceServer[] {
  if (typeof answer !== "object" || answer === null) return [];
  const listed = (answer as { iceServers?: unknown }).iceServers;
  const entries = Array.isArray(listed) ? listed : [listed];
  const servers: IceServer[] = [];
  for (const entry of entries) {
    if (typeof entry !== "object" || entry === null) continue;
    const { urls, username, credential } = entry as { urls?: unknown; username?: unknown; credential?: unknown };
    if (typeof username !== "string" || typeof credential !== "string" || !username || !credential) continue;
    const all = typeof urls === "string" ? [urls] : Array.isArray(urls) ? urls : [];
    const relays = all.filter((url): url is string =>
      typeof url === "string" && /^turn:/.test(url) && !/transport=tcp/.test(url) && !/:53(\?|$)/.test(url));
    if (relays.length > 0) servers.push({ urls: relays, username, credential });
  }
  return servers;
}

/** One credential as the ledger keeps it. */
export interface Credential {
  id: string;
  username: string;
  room: string;
  member: string;
  address: string;
  issuedAt: number;
  expiresAt: number;
}

export interface UsageReading {
  month: string;
  egressBytes: number;
  at: number;
}

export type IssueResult =
  | { iceServers: IceServer[]; expiresAt: number; id: string }
  | { error: "off" | "stopped" | "busy" | "limit" | "blocked" | "failed" };

interface LedgerStorage {
  get(key: string): Promise<unknown>;
  put(key: string, value: unknown): Promise<void>;
  delete(key: string): Promise<boolean | void>;
  getAlarm?(): Promise<number | null>;
  setAlarm(at: number): Promise<void>;
}

/**
 * Every relay credential of the deployment, in one Durable Object ("relay"). Rooms ask it to issue
 * (POST /issue) and to revoke (POST /revoke); its alarm is the watchdog.
 */
export class RelayLedger {
  #storage: LedgerStorage;
  #env: RelayEnv;

  constructor(ctx: { storage: LedgerStorage }, env: RelayEnv) {
    this.#storage = ctx.storage;
    this.#env = env;
  }

  #now(): number {
    return this.#env.NOW ? this.#env.NOW() : Date.now();
  }

  #fetch(): Fetcher {
    return this.#env.TURN_FETCH ?? ((input, init) => fetch(input, init));
  }

  async #active(): Promise<Credential[]> {
    const now = this.#now();
    const stored = ((await this.#storage.get("creds")) as Credential[] | undefined) ?? [];
    return stored.filter((c) => c.expiresAt > now);
  }

  async fetch(request: Request): Promise<Response> {
    const url = new URL(request.url);
    if (request.method === "GET" && url.pathname === "/status") return Response.json(await this.status());
    if (request.method !== "POST") return new Response("Not found.\n", { status: 404 });
    const body = (await request.json().catch(() => null)) as Record<string, unknown> | null;
    if (!body) return new Response("Invalid JSON.\n", { status: 400 });
    if (url.pathname === "/issue") {
      const { room, member, address } = body;
      if (typeof room !== "string" || typeof member !== "string" || typeof address !== "string") {
        return new Response("Invalid request.\n", { status: 400 });
      }
      return Response.json(await this.issue(room, member, address));
    }
    if (url.pathname === "/revoke") {
      const { room, member } = body;
      if (typeof room !== "string" || (member !== undefined && typeof member !== "string")) {
        return new Response("Invalid request.\n", { status: 400 });
      }
      return Response.json({ revoked: await this.revoke((c) => c.room === room && (member === undefined || c.member === member)) });
    }
    return new Response("Not found.\n", { status: 404 });
  }

  async status() {
    const active = await this.#active();
    const day = new Date(this.#now()).toISOString().slice(0, 10);
    return {
      enabled: relayEnabled(this.#env),
      active: active.length,
      issuedToday: ((await this.#storage.get(`issued:${day}`)) as number | undefined) ?? 0,
      usage: ((await this.#storage.get("usage")) as UsageReading | undefined) ?? null,
      stopped: (await this.#stopped()) ?? null,
    };
  }

  /** Why nothing goes out this month (the monthly stop), or undefined. */
  async #stopped(): Promise<string | undefined> {
    const stop = (await this.#storage.get("stopped")) as { month: string; reason: string } | undefined;
    if (!stop) return undefined;
    if (stop.month !== monthOf(this.#now()).month) {
      await this.#storage.delete("stopped");
      return undefined;
    }
    return stop.reason;
  }

  /** This month's usage, re-read when older than USAGE_TTL_MS; null when it cannot be known. */
  async #usage(force = false): Promise<UsageReading | null> {
    const now = this.#now();
    const { month } = monthOf(now);
    const kept = (await this.#storage.get("usage")) as UsageReading | undefined;
    if (!force && kept && kept.month === month && now - kept.at < USAGE_TTL_MS && now >= kept.at) return kept;
    const egressBytes = await monthEgressBytes(this.#env, now, this.#fetch());
    if (egressBytes === null) return null;
    const reading = { month, egressBytes, at: now };
    await this.#storage.put("usage", reading);
    return reading;
  }

  async issue(room: string, member: string, address: string): Promise<IssueResult> {
    if (!relayEnabled(this.#env)) return { error: "off" };
    const settings = relaySettings(this.#env);
    const now = this.#now();
    const blocked = ((await this.#storage.get("blocked")) as Record<string, number> | undefined) ?? {};
    if ((blocked[address] ?? 0) > now) return { error: "blocked" };
    if (await this.#stopped()) return { error: "stopped" };
    // After missed readings, only both readings the watchdog makes let credentials out again.
    const failures = ((await this.#storage.get("failures")) as number | undefined) ?? 0;
    if (failures >= WATCH_FAILURES_STOP) {
      const fresh = await this.#usage(true);
      const watch = fresh ? await egressByCredential(this.#env, now - settings.ttlS * 1000, now, this.#fetch()) : null;
      if (!fresh || !watch) return { error: "stopped" };
      await this.#storage.put("failures", 0);
    }
    const usage = await this.#usage();
    if (!usage) return { error: "stopped" };
    if (usage.egressBytes >= settings.stopBytes) {
      await this.#stop("monthly stop");
      return { error: "stopped" };
    }
    const active = await this.#active();
    if (active.length >= settings.maxActive) return { error: "busy" };
    if (active.filter((c) => c.address === address).length >= settings.perAddress) return { error: "limit" };
    const day = new Date(now).toISOString().slice(0, 10);
    const issuedToday = ((await this.#storage.get(`issued:${day}`)) as number | undefined) ?? 0;
    if (issuedToday >= settings.maxDaily) return { error: "busy" };

    const id = newCredentialId();
    let servers: IceServer[] = [];
    try {
      const response = await this.#fetch()(`${this.#env.TURN_API ?? TURN_API}/${this.#env.TURN_KEY_ID}/credentials/generate-ice-servers`, {
        method: "POST",
        headers: { Authorization: `Bearer ${this.#env.TURN_KEY_API_TOKEN}`, "Content-Type": "application/json" },
        body: JSON.stringify({ ttl: settings.ttlS, customIdentifier: id }),
      });
      if (!response.ok) {
        console.warn(`relay credentials: the TURN service answered ${response.status}`);
        return { error: "failed" };
      }
      servers = relayServers(await response.json());
    } catch (error) {
      console.warn(`relay credentials: ${String(error)}`);
      return { error: "failed" };
    }
    if (servers.length === 0) return { error: "failed" };
    const expiresAt = now + settings.ttlS * 1000;
    // One username per answer (Cloudflare gives every URL the same one).
    const credential: Credential = { id, username: servers[0].username, room, member, address, issuedAt: now, expiresAt };
    await this.#storage.put("creds", [...active, credential]);
    await this.#storage.put(`issued:${day}`, issuedToday + 1);
    await this.#arm();
    return { iceServers: servers, expiresAt, id };
  }

  /** Revokes the active credentials that match; returns how many. A revoke the API refused is tried
   * again at the next watch. */
  async revoke(match: (c: Credential) => boolean): Promise<number> {
    const active = await this.#active();
    const going = active.filter(match);
    if (going.length === 0) return 0;
    await this.#storage.put("creds", active.filter((c) => !match(c)));
    const pending = ((await this.#storage.get("pending-revoke")) as Credential[] | undefined) ?? [];
    const failed: Credential[] = [];
    for (const credential of going) {
      if (!(await this.#revokeOne(credential.username))) failed.push(credential);
    }
    if (failed.length > 0) {
      await this.#storage.put("pending-revoke", [...pending, ...failed]);
      await this.#arm();
    }
    return going.length;
  }

  async #revokeOne(username: string): Promise<boolean> {
    try {
      const response = await this.#fetch()(
        `${this.#env.TURN_API ?? TURN_API}/${this.#env.TURN_KEY_ID}/credentials/${encodeURIComponent(username)}/revoke`,
        { method: "POST", headers: { Authorization: `Bearer ${this.#env.TURN_KEY_API_TOKEN}` } },
      );
      // 404: already gone (expired) is as good as revoked.
      return response.ok || response.status === 404;
    } catch (error) {
      console.warn(`relay revoke: ${String(error)}`);
      return false;
    }
  }

  async #stop(reason: string): Promise<void> {
    await this.#storage.put("stopped", { month: monthOf(this.#now()).month, reason });
    await this.revoke(() => true);
  }

  async #arm(): Promise<void> {
    const at = this.#now() + WATCH_MS;
    const current = this.#storage.getAlarm ? await this.#storage.getAlarm() : null;
    if (current === null || current === undefined || current > at) await this.#storage.setAlarm(at);
  }

  /** The watchdog: retries failed revokes, reads the month and each credential's relayed bytes. */
  async alarm(): Promise<void> {
    const now = this.#now();
    const settings = relaySettings(this.#env);
    const pending = ((await this.#storage.get("pending-revoke")) as Credential[] | undefined) ?? [];
    const still = [];
    for (const credential of pending) {
      if (credential.expiresAt > now && !(await this.#revokeOne(credential.username))) still.push(credential);
    }
    await this.#storage.put("pending-revoke", still);

    const active = await this.#active();
    await this.#storage.put("creds", active);
    if (active.length === 0) {
      if (still.length > 0) await this.#storage.setAlarm(now + WATCH_MS);
      return;
    }
    const usage = await this.#usage(true);
    const since = Math.min(...active.map((c) => c.issuedAt));
    const perCredential = usage ? await egressByCredential(this.#env, since, now, this.#fetch()) : null;
    if (!usage || !perCredential) {
      const failures = (((await this.#storage.get("failures")) as number | undefined) ?? 0) + 1;
      await this.#storage.put("failures", failures);
      if (failures >= WATCH_FAILURES_REVOKE) {
        console.warn(`relay watchdog: ${failures} readings missed; every credential revoked until usage can be read`);
        await this.revoke(() => true);
      } else if (failures >= WATCH_FAILURES_STOP) {
        console.warn(`relay watchdog: ${failures} readings missed; no new credentials`);
      }
    } else {
      await this.#storage.put("failures", 0);
      if (usage.egressBytes >= settings.stopBytes) {
        console.warn(`relay watchdog: ${usage.egressBytes} bytes this month, at the stop; every credential revoked`);
        await this.#stop("monthly stop");
        return;
      }
      const abusers = active.filter((c) => {
        const minutes = Math.max(0, (now - c.issuedAt) / 60000);
        return (perCredential.get(c.id) ?? 0) > settings.burstBytes + settings.bytesPerMin * minutes;
      });
      if (abusers.length > 0) {
        const blocked = ((await this.#storage.get("blocked")) as Record<string, number> | undefined) ?? {};
        for (const c of abusers) {
          console.warn(`relay watchdog: ${c.id} relayed ${perCredential.get(c.id)} bytes; revoked, address blocked`);
          blocked[c.address] = now + BLOCK_MS;
        }
        for (const [key, until] of Object.entries(blocked)) if (until <= now) delete blocked[key];
        await this.#storage.put("blocked", blocked);
        const ids = new Set(abusers.map((c) => c.id));
        await this.revoke((c) => ids.has(c.id));
      }
    }
    if ((await this.#active()).length > 0 || still.length > 0) await this.#storage.setAlarm(now + WATCH_MS);
  }
}
