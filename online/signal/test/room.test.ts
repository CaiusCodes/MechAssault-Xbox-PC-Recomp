// node --test: games, the public list and the mesh's messages, over the fake runtime
// (support/workers.ts). The shape of DW Engine's protocol tests (MIT, LICENSE-DW-ENGINE), for a mesh
// of up to eight with no join codes.
import { test } from "node:test";
import assert from "node:assert/strict";
import worker from "../src/worker.ts";
import { ENTRY_MAX_AGE_MS, ROOM_REFRESH_MS } from "../src/directory.ts";
import { LOBBY_LIFETIME_MS } from "../src/room.ts";
import { SIGNAL_BUDGET } from "../src/limits.ts";
import { connect, gone, guestKey, hostPath, joinPath, list, say, server } from "./support/workers.ts";

const COMPAT = "mechassault-rev1";
const HOST_CANDIDATE = "candidate:1 1 UDP 2122317823 192.168.8.20 52001 typ host";
const SRFLX_CANDIDATE = "candidate:2 1 UDP 1686052607 203.0.113.9 52001 typ srflx raddr 192.168.8.20 rport 52001";
const RELAY_CANDIDATE = "candidate:3 1 UDP 16777215 104.30.1.2 40000 typ relay raddr 203.0.113.9 rport 52001 generation 0";

function offer(sdpCandidates: string[]) {
  const sdp = [
    "v=0", "o=rtc 123 0 IN IP4 192.168.8.20", "s=-", "t=0 0",
    "m=application 9 UDP/DTLS/SCTP webrtc-datachannel", "c=IN IP4 203.0.113.9", "a=mid:0",
    ...sdpCandidates.map((c) => `a=${c}`), "",
  ].join("\r\n");
  return { kind: "description", type: "offer", sdp, gen: 0 };
}

/** A clock the tests move. */
function clock(start = Date.UTC(2026, 11, 9, 5, 0, 0)) {
  const c = { now: start, NOW: () => c.now };
  return c;
}

async function game(s: ReturnType<typeof server>, extra: Record<string, string> = {}, ip = "1.2.3.4") {
  const host = await connect(s.env, hostPath(extra), ip);
  const hosted = host.heard()[0];
  assert.equal(hosted.type, "hosted");
  return { host, id: hosted.room as string };
}

test("/v1/info says what the server can do, and which STUN servers Direct players use", async () => {
  const s = server({ STUN: "stun:stun.cloudflare.com:3478, turn:evil.example:3478, stun:Bad Host:1" });
  const answer = await worker.fetch(new Request("https://signal.test/v1/info"), s.env);
  assert.deepEqual(await answer.json(), {
    type: "info", protocol: "v1", features: ["public-games", "mesh"], stun: ["stun:stun.cloudflare.com:3478"], status: "on",
  });
});

test("the emergency switch: paused, nothing is listed, hosted or joined, and a running game's room closes", async () => {
  const s = server();
  const { host, id } = await game(s);
  const member = await connect(s.env, joinPath(id), "5.6.7.8");
  assert.equal(member.heard()[0].type, "welcome");
  s.env.ONLINE_SWITCH = "off";
  s.env.NOTICE = "Paused while we fix a problem: see the project's page.";
  const answer = await (await worker.fetch(new Request("https://signal.test/v1/info"), s.env)).json();
  assert.equal(answer.status, "paused");
  assert.deepEqual(answer.features, []);
  assert.equal(answer.notice, "Paused while we fix a problem: see the project's page.");
  assert.deepEqual((await list(s.env, COMPAT)).body, { error: "paused" });
  assert.deepEqual((await connect(s.env, hostPath(), "9.9.9.9")).heard(), [{ type: "error", reason: "paused" }]);
  assert.deepEqual((await connect(s.env, joinPath(id), "9.9.9.8")).heard(), [{ type: "error", reason: "paused" }]);
  await say(s, id, host.server, { type: "ping" });
  assert.deepEqual(host.last(), { type: "error", reason: "paused" });
  assert.deepEqual(member.last(), { type: "error", reason: "paused" });
  s.env.ONLINE_SWITCH = "on";
  // typed, as the game's client keeps only messages with a type
  assert.deepEqual((await list(s.env, COMPAT)).body, { type: "games", games: [] });
});

test("a build older than the minimum is turned away before anything else", async () => {
  const s = server({ MIN_BUILD: "2" });
  const info = await (await worker.fetch(new Request("https://signal.test/v1/info"), s.env)).json();
  assert.equal(info.min_build, 2);
  assert.deepEqual((await list(s.env, COMPAT)).body, { error: "update" });
  assert.deepEqual((await connect(s.env, hostPath())).heard(), [{ type: "error", reason: "update" }]);
  const answer = await worker.fetch(new Request(`https://signal.test/v1/games?compat=${COMPAT}`, {
    headers: { "CF-Connecting-IP": "1.2.3.4", "X-Online-Build": "2" },
  }), s.env);
  assert.equal(answer.status, 200);
});

test("without its hashing secret the server refuses everything", async () => {
  const s = server({ ADDRESS_SECRET: "" });
  const answer = await worker.fetch(new Request("https://signal.test/v1/info"), s.env);
  assert.deepEqual((await answer.json()).features, []);
  assert.deepEqual((await connect(s.env, hostPath())).heard(), [{ type: "error", reason: "unavailable" }]);
  assert.deepEqual((await connect(s.env, joinPath("a".repeat(26)))).heard(), [{ type: "error", reason: "unavailable" }]);
  assert.equal((await list(s.env, COMPAT)).status, 503);
});

test("hosting and joining need a guest key", async () => {
  const s = server();
  assert.deepEqual((await connect(s.env, hostPath(), "1.2.3.4", "")).heard(), [{ type: "error", reason: "bad-request" }]);
  assert.deepEqual((await connect(s.env, hostPath(), "1.2.3.4", "too-short")).heard(), [{ type: "error", reason: "bad-request" }]);
  const { id } = await game(s);
  assert.deepEqual((await connect(s.env, joinPath(id), "5.6.7.8", "")).heard(), [{ type: "error", reason: "bad-request" }]);
});

test("a player who comes back takes their own seat: the old one goes, nobody else's", async () => {
  const s = server();
  const hostKey = guestKey();
  const { host, id } = await connect(s.env, hostPath({ seats: "3", privacy: "direct" }), "1.2.3.4", hostKey)
    .then((h) => ({ host: h, id: h.heard()[0].room as string }));
  const key = guestKey();
  const first = await connect(s.env, joinPath(id, { privacy: "direct" }), "5.6.7.8", key);
  const other = await connect(s.env, joinPath(id, { privacy: "direct" }), "9.9.9.9");
  assert.equal(first.heard()[0].you, "m2");
  // The game is full, but the same player is let back in: m2's seat goes to them as m4.
  // Its new run picked a new stand-in address, or the same: either is fine.
  const again = await connect(s.env, joinPath(id, { privacy: "direct" }), "5.6.7.9", key);
  assert.equal(again.heard()[0].type, "welcome");
  assert.equal(again.heard()[0].you, "m4");
  assert.deepEqual(again.heard()[0].members.map((m: { id: string }) => m.id), ["m1", "m3"]);
  assert.equal(first.server.closed, "replaced");
  const plain = (heard: Record<string, unknown>[]) => heard.slice(-2).map(({ addr: _addr, ...m }) => m);
  assert.deepEqual(plain(host.heard()), [{ type: "left", id: "m2" }, { type: "member", id: "m4", name: "Guest" }]);
  assert.deepEqual(plain(other.heard()), [{ type: "left", id: "m2" }, { type: "member", id: "m4", name: "Guest" }]);
  // The old socket closing later changes nothing: nobody hears a second leave, and the game is still full.
  await gone(s, id, first.server);
  assert.deepEqual(plain(host.heard()).pop(), { type: "member", id: "m4", name: "Guest" });
  assert.deepEqual((await connect(s.env, joinPath(id, { privacy: "direct" }), "8.8.8.8")).heard(), [{ type: "error", reason: "full" }]);
  // The host's own key cannot join the host's game.
  assert.deepEqual((await connect(s.env, joinPath(id, { privacy: "direct" }), "1.2.3.4", hostKey)).heard(), [{ type: "error", reason: "bad-request" }]);
  // Guest ids are never shown to players or in the list.
  const everything = JSON.stringify([host.heard(), other.heard(), again.heard(), await list(s.env, COMPAT)]);
  assert.ok(!everything.includes(key) && !everything.includes("guest"));
});

test("a hosted game is listed by its internal id and public fields only, for its own compatibility key", async () => {
  const s = server();
  const { id } = await game(s, { addr: "10.1.2.3" });
  assert.match(id, /^[a-z2-7]{26}$/);
  const { body } = await list(s.env, COMPAT);
  assert.equal(body.games!.length, 1);
  assert.deepEqual(Object.keys(body.games![0]).sort(),
    ["addr", "beacon", "capacity", "compat", "createdAt", "hostName", "id", "mode", "open", "phase", "players", "updatedAt"]);
  assert.deepEqual([body.games![0].id, body.games![0].hostName, body.games![0].players, body.games![0].capacity],
    [id, "Host", 1, 8]);
  assert.deepEqual([body.games![0].addr, body.games![0].beacon], ["10.1.2.3", null]);
  assert.doesNotMatch(JSON.stringify(body), /1\.2\.3\.4|addressKey|joinCode/);
  assert.deepEqual((await list(s.env, "mechassault-rev0")).body.games, []);
  assert.equal((await list(s.env, "Bad Key!")).status, 400);
});

test("the host's game announcement is listed for searching games, checked and spaced out", async () => {
  const c = clock();
  const s = server({ NOW: c.NOW });
  const { host, id } = await game(s, { privacy: "direct", addr: "10.9.8.7" });
  const a = await connect(s.env, joinPath(id, { privacy: "direct" }), "5.6.7.8");
  const announcement = Buffer.from(new Uint8Array(273).fill(7)).toString("base64url");
  // Only the host's, only a valid one: a member's, a huge one or a bad port are ignored.
  await say(s, id, a.server, { type: "beacon", port: 1001, data: announcement });
  await say(s, id, host.server, { type: "beacon", port: 1001, data: Buffer.alloc(600).toString("base64url") });
  await say(s, id, host.server, { type: "beacon", port: 70000, data: announcement });
  await say(s, id, host.server, { type: "beacon", port: 1001, data: "not base64!" });
  assert.equal((await list(s.env, COMPAT)).body.games![0].beacon, null);
  await say(s, id, host.server, { type: "beacon", port: 1001, data: announcement });
  assert.deepEqual((await list(s.env, COMPAT)).body.games![0].beacon, { port: 1001, data: announcement });
  // A second one too soon is refused; after the spacing it replaces the first.
  const next = Buffer.from(new Uint8Array(273).fill(8)).toString("base64url");
  await say(s, id, host.server, { type: "beacon", port: 1001, data: next });
  assert.deepEqual(host.last(), { type: "beacon", error: "too-soon" });
  c.now += 10_000;
  await say(s, id, host.server, { type: "beacon", port: 1001, data: next });
  const listed = (await list(s.env, COMPAT, "4.4.4.4")).body.games![0];
  assert.deepEqual([listed.addr, listed.beacon], ["10.9.8.7", { port: 1001, data: next }]);
});

test("hosting and joining need a stand-in address in 10.0.0.0/8", async () => {
  const s = server();
  for (const addr of ["", "192.168.1.5", "10.0.0.0", "10.0.0.255", "10.256.0.1", "10.01.0.1", "10.0.0.1 "]) {
    assert.deepEqual((await connect(s.env, hostPath({ addr }))).heard(), [{ type: "error", reason: "bad-request" }], addr);
  }
  const { id } = await game(s);
  assert.deepEqual((await connect(s.env, joinPath(id, { addr: "127.0.0.1" }), "5.6.7.8")).heard(), [{ type: "error", reason: "bad-request" }]);
});

test("hosting refuses a bad nickname, a missing privacy choice, odd seats or mode", async () => {
  const s = server();
  for (const [extra, reason] of [
    [{ name: "" }, "bad-name"], [{ name: "<script>" }, "bad-name"], [{ name: "x".repeat(17) }, "bad-name"],
    [{ privacy: "" }, "bad-request"], [{ privacy: "both" }, "bad-request"], [{ seats: "9" }, "bad-request"],
    [{ seats: "1" }, "bad-request"], [{ mode: "Death Match" }, "bad-request"], [{ compat: "" }, "bad-request"],
  ] as const) {
    const refused = await connect(s.env, hostPath(extra));
    assert.deepEqual(refused.heard(), [{ type: "error", reason }], JSON.stringify(extra));
    assert.equal(refused.server.closed, reason);
  }
  assert.deepEqual((await list(s.env, COMPAT)).body.games, []);
});

test("a Private member hears when there is no relay: it cannot connect, and is never moved to Direct", async () => {
  const s = server();
  const { host, id } = await game(s);
  const guest = await connect(s.env, joinPath(id));
  assert.deepEqual(guest.heard().slice(1), [{ type: "relay", error: "off" }]);
  assert.deepEqual(host.last(), { type: "relay", error: "off" });
});

test("a mesh of three: everyone hears who is in, and a newcomer offers to each member", async () => {
  const s = server();
  const { host, id } = await game(s, { privacy: "direct", addr: "10.0.0.1" });
  const a = await connect(s.env, joinPath(id, { name: "Ann", privacy: "direct", addr: "10.0.0.2" }), "5.6.7.8");
  assert.deepEqual(a.heard(), [{
    type: "welcome", room: id, you: "m2", host: "m1", seats: 8, members: [{ id: "m1", name: "Host", addr: "10.0.0.1" }],
  }]);
  assert.deepEqual(host.last(), { type: "member", id: "m2", name: "Ann", addr: "10.0.0.2" });
  // Two members never share a stand-in address.
  assert.deepEqual((await connect(s.env, joinPath(id, { addr: "10.0.0.2" }), "7.7.7.7")).heard(), [{ type: "error", reason: "taken" }]);
  const b = await connect(s.env, joinPath(id, { name: "Bo", addr: "10.0.0.3" }), "9.9.9.9");
  assert.deepEqual(b.last(), { type: "relay", error: "off" });
  assert.deepEqual(b.heard()[0].members, [{ id: "m1", name: "Host", addr: "10.0.0.1" }, { id: "m2", name: "Ann", addr: "10.0.0.2" }]);
  assert.deepEqual(host.last(), { type: "member", id: "m3", name: "Bo", addr: "10.0.0.3" });
  assert.deepEqual(a.last(), { type: "member", id: "m3", name: "Bo", addr: "10.0.0.3" });
  assert.equal((await list(s.env, COMPAT)).body.games![0].players, 3);

  // Bo's offer to Ann reaches Ann alone, marked from Bo; Bo cannot write as someone else.
  const data = offer([]);
  await say(s, id, b.server, { type: "signal", to: "m2", from: "m1", data });
  assert.deepEqual(a.last(), { type: "signal", from: "m3", data: { ...data, sdp: a.last().data.sdp } });
  assert.equal(host.last().type, "member");
  // To nobody, to itself, or not a signal: nothing passes.
  for (const bad of [
    { type: "signal", to: "m9", data }, { type: "signal", to: "m3", data },
    { type: "signal", to: "m2", data: { kind: "description", type: "offer", sdp: "", gen: 0 } },
    { type: "signal", to: "m2", data: { kind: "candidate", candidate: RELAY_CANDIDATE, mid: "0", gen: -1 } },
    { type: "signal", to: "m2", data: { kind: "note", text: "hello" } },
  ]) {
    const before = a.heard().length;
    await say(s, id, b.server, bad);
    assert.equal(a.heard().length, before, JSON.stringify(bad));
  }
  await say(s, id, b.server, "not json");
  await say(s, id, b.server, "x".repeat(20000));
});

test("a Private member's messages carry no address but its relay's", async () => {
  const s = server();
  const { host, id } = await game(s, { privacy: "direct" });
  const guest = await connect(s.env, joinPath(id, { privacy: "private" }));
  await say(s, id, guest.server, { type: "signal", to: "m1", data: offer([HOST_CANDIDATE, SRFLX_CANDIDATE, RELAY_CANDIDATE]) });
  const sdp = host.last().data.sdp as string;
  assert.doesNotMatch(sdp, /192\.168\.8\.20|203\.0\.113\.9|typ host|typ srflx|generation/);
  assert.match(sdp, /a=candidate:3 1 UDP 16777215 104\.30\.1\.2 40000 typ relay raddr 0\.0\.0\.0 rport 0\r\n/);
  assert.match(sdp, /c=IN IP4 0\.0\.0\.0/);
  assert.match(sdp, /o=rtc 123 0 IN IP4 127\.0\.0\.1/);
  for (const candidate of [HOST_CANDIDATE, SRFLX_CANDIDATE, "candidate:4 1 UDP 1 abcd.local 5000 typ host",
    "candidate:5 1 TCP 1 104.30.1.2 40000 typ relay", "candidate:6 1 UDP 1 104.30.1.2 40000 typ relay\r\nx"]) {
    const before = host.heard().length;
    await say(s, id, guest.server, { type: "signal", to: "m1", data: { kind: "candidate", candidate, mid: "0", gen: 0 } });
    assert.equal(host.heard().length, before, candidate);
  }
  await say(s, id, guest.server, { type: "signal", to: "m1", data: { kind: "candidate", candidate: RELAY_CANDIDATE, mid: "0", gen: 2 } });
  assert.deepEqual(host.last().data, {
    kind: "candidate", candidate: "candidate:3 1 UDP 16777215 104.30.1.2 40000 typ relay raddr 0.0.0.0 rport 0", mid: "0", gen: 2,
  });
  // The Direct host's own candidates pass as they are: its address is its own choice.
  await say(s, id, host.server, { type: "signal", to: "m2", data: { kind: "candidate", candidate: HOST_CANDIDATE, mid: "0", gen: 0 } });
  assert.equal(guest.last().data.candidate, HOST_CANDIDATE);
});

test("no candidate at an address no peer can be at passes, from a Direct or a Private member", async () => {
  const s = server();
  const { host, id } = await game(s, { privacy: "direct" });
  const guest = await connect(s.env, joinPath(id, { privacy: "direct" }));
  const never = ["0.0.0.0", "127.0.0.1", "224.0.0.251", "255.255.255.255", "240.1.2.3", "::", "::1", "ff02::1",
    "::ffff:127.0.0.1", "::ffff:7f00:1", "1:2:3"];
  for (const address of never) {
    const before = host.heard().length;
    const candidate = `candidate:4 1 UDP 2122317821 ${address} 5000 typ host`;
    await say(s, id, guest.server, { type: "signal", to: "m1", data: { kind: "candidate", candidate, mid: "0", gen: 0 } });
    assert.equal(host.heard().length, before, address);
    const relay = `candidate:5 1 UDP 16777215 ${address} 40000 typ relay`;
    await say(s, id, guest.server, { type: "signal", to: "m1", data: { kind: "candidate", candidate: relay, mid: "0", gen: 0 } });
    assert.equal(host.heard().length, before, address);
  }
  await say(s, id, guest.server, {
    type: "signal", to: "m1",
    data: offer([HOST_CANDIDATE, "candidate:7 1 UDP 1 127.0.0.1 5000 typ host", "candidate:8 1 UDP 1 ff02::1 5000 typ host"]),
  });
  const sdp = host.last().data.sdp as string;
  assert.match(sdp, /192\.168\.8\.20/);
  assert.doesNotMatch(sdp, /127\.0\.0\.1 5000|ff02::1/);
  for (const address of ["192.168.8.20", "10.1.2.3", "169.254.3.3", "2001:db8::1", "fe80::1", "::ffff:192.168.1.2"]) {
    const candidate = `candidate:4 1 UDP 2122317821 ${address} 5000 typ host`;
    await say(s, id, guest.server, { type: "signal", to: "m1", data: { kind: "candidate", candidate, mid: "0", gen: 0 } });
    assert.equal(host.last().data.candidate, candidate, address);
  }
});

test("the local tests' switch passes Direct members' loopback candidates, and nothing else it would refuse", async () => {
  const s = server({ LOCAL_TEST_LOOPBACK: "allow" } as never);
  const { host, id } = await game(s, { privacy: "direct" });
  const guest = await connect(s.env, joinPath(id, { privacy: "direct" }));
  const loop = "candidate:4 1 UDP 2122317821 127.0.0.1 5000 typ host";
  await say(s, id, guest.server, { type: "signal", to: "m1", data: { kind: "candidate", candidate: loop, mid: "0", gen: 0 } });
  assert.equal(host.last().data.candidate, loop);
  const before = host.heard().length;
  for (const address of ["0.0.0.0", "224.0.0.251", "::1"]) {
    const candidate = `candidate:4 1 UDP 2122317821 ${address} 5000 typ host`;
    await say(s, id, guest.server, { type: "signal", to: "m1", data: { kind: "candidate", candidate, mid: "0", gen: 0 } });
  }
  assert.equal(host.heard().length, before);
});

test("a full game, another version or an unknown id is refused before the socket is accepted", async () => {
  const s = server();
  const { id } = await game(s, { seats: "2" });
  await connect(s.env, joinPath(id));
  const full = await connect(s.env, joinPath(id));
  assert.deepEqual(full.heard(), [{ type: "error", reason: "full" }]);
  const { id: other } = await game(s, {}, "2.2.2.2");
  assert.deepEqual((await connect(s.env, joinPath(other, { compat: "mechassault-rev0" }))).heard(), [{ type: "error", reason: "version" }]);
  assert.deepEqual((await connect(s.env, joinPath("a".repeat(26)))).heard(), [{ type: "error", reason: "no-room" }]);
  assert.deepEqual((await connect(s.env, joinPath("K7Q2"))).heard(), [{ type: "error", reason: "no-room" }]);
  assert.deepEqual((await connect(s.env, joinPath(other, { privacy: "" }))).heard(), [{ type: "error", reason: "bad-request" }]);
});

test("a member leaving is heard by the others; the host leaving ends the game and its listing", async () => {
  const s = server();
  const { host, id } = await game(s);
  const a = await connect(s.env, joinPath(id));
  const b = await connect(s.env, joinPath(id));
  await gone(s, id, a.server);
  assert.deepEqual(host.last(), { type: "left", id: "m2" });
  assert.deepEqual(b.last(), { type: "left", id: "m2" });
  assert.equal((await list(s.env, COMPAT)).body.games![0].players, 2);
  await gone(s, id, host.server);
  assert.deepEqual(b.last(), { type: "error", reason: "closed" });
  assert.equal(b.server.closed, "closed");
  assert.deepEqual((await list(s.env, COMPAT)).body.games, []);
  assert.deepEqual((await connect(s.env, joinPath(id))).heard(), [{ type: "error", reason: "no-room" }]);
});

test("only the host may remove a member or say how the game goes", async () => {
  const s = server();
  const { host, id } = await game(s);
  const a = await connect(s.env, joinPath(id));
  const b = await connect(s.env, joinPath(id));
  await say(s, id, a.server, { type: "kick", id: "m3" });
  await say(s, id, a.server, { type: "state", phase: "playing", open: false });
  assert.equal(b.server.closed, null);
  assert.equal((await list(s.env, COMPAT)).body.games!.length, 1);
  await say(s, id, host.server, { type: "kick", id: "m3" });
  assert.deepEqual(b.heard().at(-1), { type: "error", reason: "kicked" });
  assert.deepEqual(a.last(), { type: "left", id: "m3" });
  // A game under way that takes nobody leaves the list; open again, it is back.
  await say(s, id, host.server, { type: "state", phase: "playing", open: false });
  assert.deepEqual((await list(s.env, COMPAT)).body.games, []);
  assert.deepEqual((await connect(s.env, joinPath(id))).heard(), [{ type: "error", reason: "full" }]);
  await say(s, id, host.server, { type: "state", phase: "playing", open: true });
  assert.equal((await list(s.env, COMPAT)).body.games![0].phase, "playing");
});

test("one address hosts at most three open games; a fourth is refused and forgotten", async () => {
  const s = server();
  for (let i = 0; i < 3; i++) await game(s, {}, "7.7.7.7");
  const fourth = await connect(s.env, hostPath(), "7.7.7.7");
  assert.deepEqual(fourth.heard(), [{ type: "error", reason: "limit" }]);
  assert.equal((await list(s.env, COMPAT)).body.games!.length, 3);
  await game(s, {}, "8.8.8.8");
});

test("rate limits refuse hosting, joining and listing", async () => {
  const no = { limit: async () => ({ success: false }) };
  const s = server({ HOST_LIMIT: no, JOIN_LIMIT: no, LIST_LIMIT: no });
  assert.deepEqual((await connect(s.env, hostPath())).heard(), [{ type: "error", reason: "limit" }]);
  assert.deepEqual((await connect(s.env, joinPath("a".repeat(26)))).heard(), [{ type: "error", reason: "limit" }]);
  assert.equal((await list(s.env, COMPAT)).status, 429);
});

test("a member who floods signals is cut off for the rest of its window", async () => {
  const s = server();
  const { host, id } = await game(s);
  const guest = await connect(s.env, joinPath(id, { privacy: "direct" }));
  const data = { kind: "candidate", candidate: HOST_CANDIDATE, mid: "0", gen: 0 };
  const before = host.heard().length;
  for (let i = 0; i < SIGNAL_BUDGET + 50; i++) await say(s, id, guest.server, { type: "signal", to: "m1", data });
  assert.equal(host.heard().length - before, SIGNAL_BUDGET);
});

test("the room refreshes its listing on its beat and closes when its time is up", async () => {
  const c = clock();
  const s = server({ NOW: c.NOW });
  const { host, id } = await game(s);
  c.now += ENTRY_MAX_AGE_MS - 1000;
  await s.room(id).alarm();
  c.now += ROOM_REFRESH_MS;
  assert.equal((await list(s.env, COMPAT)).body.games!.length, 1);
  c.now += LOBBY_LIFETIME_MS;
  await s.room(id).alarm();
  assert.deepEqual(host.last(), { type: "error", reason: "expired" });
  assert.deepEqual((await list(s.env, COMPAT)).body.games, []);
});
