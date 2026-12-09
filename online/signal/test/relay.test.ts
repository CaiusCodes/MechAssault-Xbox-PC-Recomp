// node --test: relay credentials and their watchdog, with Cloudflare's TURN API and analytics faked.
// Builds on DW Engine's turn.test.ts (MIT, LICENSE-DW-ENGINE): no reading, no relay.
import { test } from "node:test";
import assert from "node:assert/strict";
import worker from "../src/worker.ts";
import {
  ANALYTICS_API, BLOCK_MS, DEFAULTS, type Fetcher, relayServers, TURN_API, USAGE_TTL_MS, WATCH_FAILURES_REVOKE,
  WATCH_FAILURES_STOP, WATCH_MS,
} from "../src/relay.ts";
import { RENEW_SPACING_MS, RENEW_WINDOW_MS } from "../src/room.ts";
import { connect, gone, hostPath, joinPath, say, server } from "./support/workers.ts";

const SECRETS = {
  RELAY_SWITCH: "on",
  TURN_KEY_ID: "key123",
  TURN_KEY_API_TOKEN: "secret",
  TURN_ANALYTICS_TOKEN: "analytics",
  CLOUDFLARE_ACCOUNT_ID: "account",
};

/** A fake Cloudflare: month usage, per-credential usage, credentials and revocations, all recorded. */
function cloudflare() {
  const api = {
    monthBytes: 0 as number | null,
    perCredential: new Map<string, number>(),
    watchFails: false,
    revokeFails: false,
    issued: [] as { ttl: number; customIdentifier: string; username: string }[],
    revoked: [] as string[],
    calls: [] as string[],
  };
  const fetcher: Fetcher = async (url, init) => {
    api.calls.push(url);
    const body = init?.body ? JSON.parse(String(init.body)) : null;
    if (url === ANALYTICS_API) {
      if (body.query.includes("RelayMonth")) {
        if (api.monthBytes === null) return new Response("down", { status: 500 });
        return Response.json({ data: { viewer: { accounts: [{ callsTurnUsageAdaptiveGroups: [{ sum: { egressBytes: api.monthBytes } }] }] } } });
      }
      if (api.watchFails) return Response.json({ data: null, errors: [{ message: "unavailable" }] });
      const groups = [...api.perCredential].map(([customIdentifier, egressBytes]) => ({ dimensions: { customIdentifier }, sum: { egressBytes } }));
      return Response.json({ data: { viewer: { accounts: [{ callsTurnUsageAdaptiveGroups: groups }] } } });
    }
    if (url.endsWith("/credentials/generate-ice-servers")) {
      const username = `user${api.issued.length + 1}`;
      api.issued.push({ ...body, username });
      return Response.json({
        iceServers: [
          { urls: ["stun:stun.cloudflare.com:3478"] },
          {
            urls: ["turn:turn.cloudflare.com:3478?transport=udp", "turn:turn.cloudflare.com:53?transport=udp",
              "turn:turn.cloudflare.com:3478?transport=tcp", "turns:turn.cloudflare.com:5349?transport=tcp"],
            username, credential: "pass",
          },
        ],
      }, { status: 201 });
    }
    const revoke = /\/credentials\/([^/]+)\/revoke$/.exec(url);
    if (revoke) {
      if (api.revokeFails) return new Response("down", { status: 503 });
      api.revoked.push(decodeURIComponent(revoke[1]));
      return new Response(null, { status: 204 });
    }
    return new Response("unexpected", { status: 500 });
  };
  return { api, fetcher };
}

function setup(extra: Record<string, unknown> = {}) {
  const cf = cloudflare();
  const c = { now: Date.UTC(2026, 11, 9, 5, 0, 0) };
  const s = server({ ...SECRETS, TURN_FETCH: cf.fetcher, NOW: () => c.now, ...extra });
  return { s, cf, c };
}

async function game(s: ReturnType<typeof server>, host = "private", ip = "1.2.3.4") {
  const h = await connect(s.env, hostPath({ privacy: host }), ip);
  return { host: h, id: h.heard()[0].room as string };
}

const relayMessages = (heard: Record<string, unknown>[]) => heard.filter((m) => m.type === "relay");

test("relayServers keeps UDP TURN only: no STUN, TCP, TLS or port 53", () => {
  assert.deepEqual(relayServers({
    iceServers: [
      { urls: ["stun:stun.cloudflare.com:3478"] },
      { urls: ["turn:a:3478?transport=udp", "turn:a:53?transport=udp", "turn:a:80?transport=tcp", "turns:a:443?transport=tcp", "turn:a:3478"], username: "u", credential: "p" },
      { urls: "turn:b:3478", username: "", credential: "p" },
    ],
  }), [{ urls: ["turn:a:3478?transport=udp", "turn:a:3478"], username: "u", credential: "p" }]);
  assert.deepEqual(relayServers(null), []);
});

test("/v1/info offers the relay only when switched on with every secret set", async () => {
  const { s } = setup();
  assert.deepEqual((await (await worker.fetch(new Request("https://signal.test/v1/info"), s.env)).json()).features,
    ["public-games", "mesh", "relay"]);
  const partial = server({ TURN_KEY_ID: "key", TURN_KEY_API_TOKEN: "secret" });
  assert.deepEqual((await (await worker.fetch(new Request("https://signal.test/v1/info"), partial.env)).json()).features,
    ["public-games", "mesh"]);
  const switchedOff = server({ ...SECRETS, RELAY_SWITCH: "off" });
  assert.deepEqual((await (await worker.fetch(new Request("https://signal.test/v1/info"), switchedOff.env)).json()).features,
    ["public-games", "mesh"]);
  const odd = server({ ...SECRETS, RELAY_STOP_GB: "lots" });
  assert.deepEqual((await (await worker.fetch(new Request("https://signal.test/v1/info"), odd.env)).json()).features,
    ["public-games", "mesh"]);
});

test("credentials go only to Private members with someone to connect to, each with its own identifier", async () => {
  const { s, cf } = setup();
  const { host, id } = await game(s);
  // Alone in its room the host has nobody to relay to: no credential, nothing asked of Cloudflare.
  assert.deepEqual(relayMessages(host.heard()), []);
  assert.deepEqual(cf.api.calls, []);
  const guest = await connect(s.env, joinPath(id), "5.6.7.8");
  const direct = await connect(s.env, joinPath(id, { privacy: "direct" }), "9.9.9.9");
  assert.equal(relayMessages(guest.heard()).length, 1);
  assert.equal(relayMessages(host.heard()).length, 1);
  assert.deepEqual(relayMessages(direct.heard()), []);
  const relay = relayMessages(guest.heard())[0] as { iceServers: { urls: string[] }[]; expiresAt: number };
  assert.deepEqual(relay.iceServers[0].urls, ["turn:turn.cloudflare.com:3478?transport=udp"]);
  assert.equal(relay.expiresAt, Date.UTC(2026, 11, 9, 5, 0, 0) + DEFAULTS.ttlS * 1000);
  assert.equal(cf.api.issued.length, 2);
  for (const issued of cf.api.issued) {
    assert.equal(issued.ttl, 30 * 60);
    assert.match(issued.customIdentifier, /^r[a-z2-7]{16}$/);
    assert.ok(!issued.customIdentifier.includes(id));
  }
  assert.notEqual(cf.api.issued[0].customIdentifier, cf.api.issued[1].customIdentifier);
  // The credentials go to their member only.
  assert.equal(JSON.stringify(direct.heard()).includes("pass"), false);
});

test("leaving, being removed or the game ending revokes that member's credentials", async () => {
  const { s, cf } = setup();
  const { host, id } = await game(s);
  const a = await connect(s.env, joinPath(id), "5.6.7.8");
  const b = await connect(s.env, joinPath(id), "6.6.6.6");
  const userOf = (heard: Record<string, unknown>[]) =>
    (relayMessages(heard)[0] as { iceServers: { username: string }[] }).iceServers[0].username;
  const [hostUser, aUser, bUser] = [userOf(host.heard()), userOf(a.heard()), userOf(b.heard())];
  await gone(s, id, a.server);
  assert.deepEqual(cf.api.revoked, [aUser]);
  await say(s, id, host.server, { type: "kick", id: "m3" });
  assert.deepEqual(cf.api.revoked, [aUser, bUser]);
  await gone(s, id, host.server);
  assert.deepEqual(cf.api.revoked, [aUser, bUser, hostUser]);
  assert.equal((await s.ledger()!.status()).active, 0);
});

test("a member may renew only near expiry, and not twice in a row", async () => {
  const { s, cf, c } = setup();
  const { host, id } = await game(s);
  await connect(s.env, joinPath(id));
  await say(s, id, host.server, { type: "relay" });
  assert.deepEqual(host.last(), { type: "relay", error: "not-now" });
  c.now += DEFAULTS.ttlS * 1000 - RENEW_WINDOW_MS + 1;
  await say(s, id, host.server, { type: "relay" });
  assert.equal(host.last().type, "relay");
  assert.ok(host.last().iceServers);
  await say(s, id, host.server, { type: "relay" });
  assert.deepEqual(host.last(), { type: "relay", error: "not-now" });
  assert.equal(cf.api.issued.length, 3);
  c.now += RENEW_SPACING_MS;
  // Still near the first credential's end? No: the renewed one has a full lifetime ahead.
  await say(s, id, host.server, { type: "relay" });
  assert.deepEqual(host.last(), { type: "relay", error: "not-now" });
});

test("at the monthly stop, or with no usage reading, no credentials go out", async () => {
  for (const monthBytes of [500e9, 900e9, null]) {
    const { s, cf } = setup();
    cf.api.monthBytes = monthBytes;
    const { host, id } = await game(s);
    const guest = await connect(s.env, joinPath(id));
    assert.deepEqual(relayMessages(guest.heard()), [{ type: "relay", error: "stopped" }], String(monthBytes));
    assert.deepEqual(relayMessages(host.heard()), [{ type: "relay", error: "stopped" }]);
    assert.equal(cf.api.issued.length, 0);
  }
  // A lower stop cuts earlier.
  const { s, cf } = setup({ RELAY_STOP_GB: 10 });
  cf.api.monthBytes = 10e9;
  const { id } = await game(s);
  assert.deepEqual(relayMessages((await connect(s.env, joinPath(id))).heard()), [{ type: "relay", error: "stopped" }]);
});

test("a usage reading is reused for a while, then read again", async () => {
  const { s, cf, c } = setup();
  const reads = () => cf.api.calls.filter((url) => url === ANALYTICS_API).length;
  const { id } = await game(s);
  await connect(s.env, joinPath(id));
  assert.equal(reads(), 1);
  await connect(s.env, joinPath(id));
  assert.equal(reads(), 1);
  c.now += USAGE_TTL_MS;
  cf.api.monthBytes = 600e9;
  const late = await connect(s.env, joinPath(id));
  assert.equal(reads(), 2);
  assert.deepEqual(relayMessages(late.heard()), [{ type: "relay", error: "stopped" }]);
});

test("limits: credentials active at once, per address, and per day", async () => {
  {
    const { s } = setup({ RELAY_MAX_ACTIVE: 2 });
    const { id } = await game(s);
    await connect(s.env, joinPath(id), "5.5.5.5");
    const third = await connect(s.env, joinPath(id), "6.6.6.6");
    assert.deepEqual(relayMessages(third.heard()), [{ type: "relay", error: "busy" }]);
  }
  {
    const { s } = setup({ RELAY_PER_ADDRESS: 2 });
    const { id } = await game(s, "private", "5.5.5.5");
    await connect(s.env, joinPath(id), "5.5.5.5");
    const third = await connect(s.env, joinPath(id), "5.5.5.5");
    assert.deepEqual(relayMessages(third.heard()), [{ type: "relay", error: "limit" }]);
    const elsewhere = await connect(s.env, joinPath(id), "7.7.7.7");
    assert.equal(relayMessages(elsewhere.heard()).length, 1);
    assert.ok((relayMessages(elsewhere.heard())[0] as { iceServers?: unknown }).iceServers);
  }
  {
    const { s, c } = setup({ RELAY_MAX_DAILY: 3 });
    const { id } = await game(s);
    await connect(s.env, joinPath(id), "5.5.5.5");
    await connect(s.env, joinPath(id), "6.6.6.6");
    const fourth = await connect(s.env, joinPath(id), "7.7.7.7");
    assert.deepEqual(relayMessages(fourth.heard()), [{ type: "relay", error: "busy" }]);
    c.now += 24 * 60 * 60 * 1000;
    const { id: next } = await game(s, "private", "8.8.8.8");
    assert.ok((relayMessages((await connect(s.env, joinPath(next), "9.9.9.9")).heard())[0] as { iceServers?: unknown }).iceServers);
  }
});

test("the watchdog revokes a credential that relays far more than a game, and blocks its address", async () => {
  const { s, cf, c } = setup();
  const { host, id } = await game(s, "private", "1.1.1.1");
  const guest = await connect(s.env, joinPath(id), "2.2.2.2");
  const [hostCred, guestCred] = cf.api.issued;
  c.now += 5 * 60 * 1000;
  // Five minutes in: a game's worth for the host (1 MB), far more for the guest (2 GB).
  cf.api.perCredential.set(hostCred.customIdentifier, 1e6);
  cf.api.perCredential.set(guestCred.customIdentifier, 2e9);
  await s.ledger()!.alarm();
  assert.deepEqual(cf.api.revoked, [guestCred.username]);
  assert.equal((await s.ledger()!.status()).active, 1);
  assert.ok(s.relayStorage.alarmAt! > c.now);
  // That address gets no relay for a day, even in another game.
  const { id: other } = await game(s, "private", "3.3.3.3");
  const again = await connect(s.env, joinPath(other), "2.2.2.2");
  assert.deepEqual(relayMessages(again.heard()), [{ type: "relay", error: "blocked" }]);
  c.now += BLOCK_MS;
  const later = await connect(s.env, joinPath(other), "2.2.2.2");
  assert.ok((relayMessages(later.heard())[0] as { iceServers?: unknown }).iceServers);
  assert.equal(host.server.closed, null);
  assert.equal(guest.server.closed, null);
});

test("the watchdog revokes everything at the monthly stop", async () => {
  const { s, cf, c } = setup();
  const { id } = await game(s);
  await connect(s.env, joinPath(id));
  c.now += WATCH_MS;
  cf.api.monthBytes = 501e9;
  await s.ledger()!.alarm();
  assert.equal(cf.api.revoked.length, 2);
  assert.equal((await s.ledger()!.status()).stopped, "monthly stop");
  // Until the month ends: a new month reads again.
  cf.api.monthBytes = 0;
  c.now = Date.UTC(2027, 0, 1, 0, 5);
  const { id: next } = await game(s, "private", "4.4.4.4");
  assert.ok((relayMessages((await connect(s.env, joinPath(next), "5.5.5.5")).heard())[0] as { iceServers?: unknown }).iceServers);
});

test("readings the watchdog cannot make stop new credentials after a few minutes", async () => {
  const { s, cf, c } = setup();
  const { id } = await game(s);
  await connect(s.env, joinPath(id));
  cf.api.watchFails = true;
  for (let i = 0; i < WATCH_FAILURES_STOP; i++) {
    c.now += WATCH_MS;
    await s.ledger()!.alarm();
  }
  const late = await connect(s.env, joinPath(id), "6.6.6.6");
  assert.deepEqual(relayMessages(late.heard()), [{ type: "relay", error: "stopped" }]);
  cf.api.watchFails = false;
  c.now += WATCH_MS;
  await s.ledger()!.alarm();
  const after = await connect(s.env, joinPath(id), "7.7.7.7");
  assert.ok((relayMessages(after.heard())[0] as { iceServers?: unknown }).iceServers);
});

test("readings missing for longer still revoke every credential, and issuing resumes once usage reads again", async () => {
  const { s, cf, c } = setup();
  const { id } = await game(s);
  await connect(s.env, joinPath(id));
  cf.api.watchFails = true;
  for (let i = 0; i < WATCH_FAILURES_REVOKE - 1; i++) {
    c.now += WATCH_MS;
    await s.ledger()!.alarm();
  }
  assert.equal(cf.api.revoked.length, 0);
  c.now += WATCH_MS;
  await s.ledger()!.alarm();
  assert.equal(cf.api.revoked.length, 2);
  assert.equal((await s.ledger()!.status()).active, 0);
  cf.api.watchFails = false;
  const { id: next } = await game(s, "private", "4.4.4.4");
  assert.ok((relayMessages((await connect(s.env, joinPath(next), "5.5.5.5")).heard())[0] as { iceServers?: unknown }).iceServers);
});

test("a revoke the API refused is tried again on the next beat", async () => {
  const { s, cf, c } = setup();
  const { id } = await game(s);
  const guest = await connect(s.env, joinPath(id));
  cf.api.revokeFails = true;
  await gone(s, id, guest.server);
  assert.deepEqual(cf.api.revoked, []);
  cf.api.revokeFails = false;
  c.now += WATCH_MS;
  await s.ledger()!.alarm();
  assert.equal(cf.api.revoked.length, 1);
});

test("without every secret nothing is asked of Cloudflare", async () => {
  for (const missing of Object.keys(SECRETS)) {
    const cf = cloudflare();
    const s = server({ ...SECRETS, [missing]: undefined, TURN_FETCH: cf.fetcher });
    const h = await connect(s.env, hostPath());
    const id = h.heard()[0].room as string;
    const guest = await connect(s.env, joinPath(id));
    assert.deepEqual(relayMessages(guest.heard()), [{ type: "relay", error: "off" }], missing);
    assert.deepEqual(cf.api.calls, [], missing);
  }
});

test("the TURN key and tokens never reach a game", async () => {
  const { s } = setup();
  const { host, id } = await game(s);
  const guest = await connect(s.env, joinPath(id));
  const everything = JSON.stringify([host.heard(), guest.heard()]);
  for (const secret of Object.values(SECRETS)) assert.equal(everything.includes(`"${secret}"`), false, secret);
  assert.equal(everything.includes(TURN_API), false);
});
