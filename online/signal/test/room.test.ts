// node --test: invitation rooms by code and the mesh's messages, over the fake runtime
// (support/workers.ts). The shape of DW Engine's protocol tests (MIT, LICENSE-DW-ENGINE), for a mesh
// of up to eight found by a seven-character code and never listed.
import { test } from "node:test";
import assert from "node:assert/strict";
import worker from "../src/worker.ts";
import { CODE_ALPHABET, newRoomCode, roomCodeOf, validRoomCode } from "../src/ids.ts";
import { CLOSED_KEPT_MS, LOBBY_LIFETIME_MS, REOPEN_MS, ROOM_BEAT_MS } from "../src/room.ts";
import { SIGNAL_BUDGET } from "../src/limits.ts";
import { connect, gone, guestKey, hostPath, joinPath, lookUp, say, server } from "./support/workers.ts";

const COMPAT = "mechassault-rev1";
const HOST_CANDIDATE = "candidate:1 1 UDP 2122317823 192.168.8.20 52001 typ host";

function offer(sdpCandidates: string[]) {
  const sdp = [
    "v=0", "o=rtc 123 0 IN IP4 192.168.8.20", "s=-", "t=0 0",
    "m=application 9 UDP/DTLS/SCTP webrtc-datachannel", "c=IN IP4 203.0.113.9", "a=mid:0",
    ...sdpCandidates.map((c) => `a=${c}`), "",
  ].join("\r\n");
  return { kind: "description", type: "offer", sdp, gen: 0 };
}

/** A clock the tests move. */
function clock(start = Date.UTC(2026, 11, 10, 5, 0, 0)) {
  const c = { now: start, NOW: () => c.now };
  return c;
}

async function game(s: ReturnType<typeof server>, extra: Record<string, string> = {}, ip = "1.2.3.4") {
  const host = await connect(s.env, hostPath(extra), ip);
  const hosted = host.heard()[0];
  assert.equal(hosted.type, "hosted");
  return { host, code: hosted.room as string };
}

test("room codes: seven characters from 30 that cannot be mixed up, every one equally likely", () => {
  assert.equal(CODE_ALPHABET.length, 30);
  for (const c of "01ILOU") assert.ok(!CODE_ALPHABET.includes(c), c);
  const counts = new Map<string, number>();
  for (let i = 0; i < 3000; i++) {
    const code = newRoomCode();
    assert.ok(validRoomCode(code), code);
    for (const c of code) counts.set(c, (counts.get(c) ?? 0) + 1);
  }
  // 21,000 characters: 700 each expected; a biased generator would be far off
  assert.equal(counts.size, 30);
  for (const [c, n] of counts) assert.ok(n > 550 && n < 850, `${c}: ${n}`);
  // bytes 240 to 255 are dropped, not folded onto the first characters
  let calls = 0;
  const highThenLow = (values: Uint8Array) => values.fill(calls++ === 0 ? 255 : 1);
  assert.equal(newRoomCode(highThenLow), "3333333");
  assert.equal(roomCodeOf(" k7q2xmw "), "K7Q2XMW");
  for (const bad of ["K7Q2XM", "K7Q2XMWW", "K7Q2XM0", "K7Q2XMI", "K7Q2XMO", "K7Q2XMU", "K7Q2-XM", ""]) {
    assert.equal(roomCodeOf(bad), null, bad);
  }
});

test("/v1/info says what the server can do, and which STUN servers players use", async () => {
  const s = server({ STUN: "stun:stun.cloudflare.com:3478, turn:evil.example:3478, stun:Bad Host:1" });
  const answer = await worker.fetch(new Request("https://signal.test/v1/info"), s.env);
  assert.deepEqual(await answer.json(), {
    type: "info", protocol: "v1", features: ["codes", "mesh"], code_length: 7, stun: ["stun:stun.cloudflare.com:3478"],
    status: "on",
  });
});

test("there is no list of games", async () => {
  const s = server();
  await game(s);
  for (const path of ["/v1/games?compat=mechassault-rev1", "/v1/rooms", "/v1/rooms/", "/v1/rooms?compat=mechassault-rev1"]) {
    const answer = await worker.fetch(new Request(`https://signal.test${path}`), s.env);
    assert.ok(answer.status === 426 || answer.status === 404, path);
    assert.doesNotMatch(await answer.text(), /room|addr|beacon/i, path);
  }
});

test("the host gets a code; a player with it sees the room's seats and the host's stand-in, nothing else", async () => {
  const s = server();
  const { code } = await game(s, { addr: "10.1.2.3", seats: "4" });
  assert.ok(validRoomCode(code), code);
  const { status, body } = await lookUp(s.env, code);
  assert.equal(status, 200);
  assert.deepEqual(body, { type: "room", room: { id: code, addr: "10.1.2.3", players: 1, capacity: 4, beacon: null } });
  // typed in lower case, it is the same room
  assert.deepEqual((await lookUp(s.env, code.toLowerCase(), COMPAT, "5.5.5.5")).body.room?.id, code);
  assert.doesNotMatch(JSON.stringify(body), /1\.2\.3\.4|address|guest|Host/);
  // over WebSocket, as the game asks: the same answer on a socket that closes
  const socket = await connect(s.env, `/v1/rooms/${code}?compat=${COMPAT}`);
  assert.deepEqual(socket.heard(), [body]);
  assert.equal(socket.server.closed, "snapshot");
});

test("a wrong code, another version, a full room or a started game: each says why", async () => {
  const s = server();
  assert.deepEqual((await lookUp(s.env, "K7Q2XMW")).body, { type: "error", reason: "no-room" });
  assert.equal((await lookUp(s.env, "K7Q2XMW")).status, 404);
  assert.deepEqual((await lookUp(s.env, "K7Q")).body, { type: "error", reason: "no-room" });
  assert.deepEqual((await lookUp(s.env, "../../x")).body, { type: "error", reason: "no-room" });
  const { host, code } = await game(s, { seats: "2" });
  assert.deepEqual((await lookUp(s.env, code, "mechassault-rev0")).body, { type: "error", reason: "version" });
  assert.equal((await lookUp(s.env, code, "Bad Key!")).status, 400);
  await connect(s.env, joinPath(code), "5.6.7.8");
  assert.deepEqual((await lookUp(s.env, code)).body, { type: "error", reason: "full" });
  assert.deepEqual((await connect(s.env, joinPath(code), "6.6.6.6")).heard(), [{ type: "error", reason: "full" }]);
  const other = await game(s, {}, "2.2.2.2");
  await say(s, other.code, other.host.server, { type: "state", phase: "playing" });
  assert.deepEqual((await lookUp(s.env, other.code)).body, { type: "error", reason: "started" });
  assert.deepEqual((await connect(s.env, joinPath(other.code), "7.7.7.7")).heard(), [{ type: "error", reason: "started" }]);
  // back in its Staging, it takes players again
  await say(s, other.code, other.host.server, { type: "state", phase: "lobby" });
  assert.equal((await lookUp(s.env, other.code)).body.type, "room");
  assert.equal(host.server.closed, null);
});

test("a closed room's code says so, stays taken, and is freed later", async () => {
  const c = clock();
  const s = server({ NOW: c.NOW });
  const { host, code } = await game(s);
  const guest = await connect(s.env, joinPath(code), "5.6.7.8");
  await gone(s, code, host.server);
  assert.deepEqual(guest.last(), { type: "error", reason: "closed" });
  assert.deepEqual((await lookUp(s.env, code)).body, { type: "error", reason: "closed" });
  assert.deepEqual((await connect(s.env, joinPath(code), "6.6.6.6")).heard(), [{ type: "error", reason: "closed" }]);
  // a new host cannot get the same code meanwhile
  const query = new URLSearchParams({
    code, compat: COMPAT, mode: "system-link", name: "Host", seats: "8", address: "a", guest: "g", addr: "10.0.0.1",
  });
  assert.equal((await s.room(code).fetch(new Request(`https://room/host?${query}`))).status, 409);
  c.now += CLOSED_KEPT_MS;
  await s.room(code).alarm();
  assert.deepEqual((await lookUp(s.env, code)).body, { type: "error", reason: "no-room" });
  assert.equal(s.storage(code).map.size, 0);
});

test("a host back after a match opens its room again under the same code; nobody else can", async () => {
  const c = clock();
  const s = server({ NOW: c.NOW });
  const key = guestKey();
  const first = await connect(s.env, hostPath(), "1.2.3.4", key);
  const code = first.heard()[0].room as string;
  await gone(s, code, first.server);
  // another player asking for that code gets a new one
  const other = await connect(s.env, hostPath({ reopen: code }), "1.2.3.4");
  assert.notEqual(other.heard()[0].room, code);
  // the same host gets it back, and a player with the old invitation finds the new game
  const again = await connect(s.env, hostPath({ reopen: code }), "1.2.3.4", key);
  assert.deepEqual(again.heard()[0], { type: "hosted", room: code, you: "m1", seats: 8 });
  assert.equal((await lookUp(s.env, code)).body.type, "room");
  // asked while its room is still open (the old game's socket not closed yet): the old room ends first
  const third = await connect(s.env, hostPath({ reopen: code }), "1.2.3.4", key);
  assert.equal(third.heard()[0].room, code);
  assert.deepEqual(again.last(), { type: "error", reason: "closed" });
  // too late: a new code, and the old one stays closed
  await gone(s, code, third.server);
  c.now += REOPEN_MS;
  const late = await connect(s.env, hostPath({ reopen: code }), "1.2.3.4", key);
  assert.notEqual(late.heard()[0].room, code);
  assert.deepEqual((await lookUp(s.env, code)).body, { type: "error", reason: "closed" });
  // a nonsense code is ignored
  const odd = await connect(s.env, hostPath({ reopen: "not-a-code" }), "1.2.3.4", key);
  assert.equal(odd.heard()[0].type, "hosted");
});

test("the emergency switch: paused, nothing is looked up, hosted or joined, and a running room closes", async () => {
  const s = server();
  const { host, code } = await game(s);
  const member = await connect(s.env, joinPath(code), "5.6.7.8");
  assert.equal(member.heard()[0].type, "welcome");
  s.env.ONLINE_SWITCH = "off";
  s.env.NOTICE = "Paused while we fix a problem: see the project's page.";
  const answer = await (await worker.fetch(new Request("https://signal.test/v1/info"), s.env)).json();
  assert.equal(answer.status, "paused");
  assert.deepEqual(answer.features, []);
  assert.equal(answer.notice, "Paused while we fix a problem: see the project's page.");
  assert.deepEqual((await lookUp(s.env, code)).body, { type: "error", reason: "paused" });
  assert.deepEqual((await connect(s.env, hostPath(), "9.9.9.9")).heard(), [{ type: "error", reason: "paused" }]);
  assert.deepEqual((await connect(s.env, joinPath(code), "9.9.9.8")).heard(), [{ type: "error", reason: "paused" }]);
  await say(s, code, host.server, { type: "ping" });
  assert.deepEqual(host.last(), { type: "error", reason: "paused" });
  assert.deepEqual(member.last(), { type: "error", reason: "paused" });
});

test("a build older than the minimum is turned away before anything else", async () => {
  const s = server({ MIN_BUILD: "2" });
  const info = await (await worker.fetch(new Request("https://signal.test/v1/info"), s.env)).json();
  assert.equal(info.min_build, 2);
  assert.deepEqual((await lookUp(s.env, "K7Q2XMW")).body, { type: "error", reason: "update" });
  assert.deepEqual((await connect(s.env, hostPath())).heard(), [{ type: "error", reason: "update" }]);
});

test("without its hashing secret the server refuses everything", async () => {
  const s = server({ ADDRESS_SECRET: "" });
  const answer = await worker.fetch(new Request("https://signal.test/v1/info"), s.env);
  assert.deepEqual((await answer.json()).features, []);
  assert.deepEqual((await connect(s.env, hostPath())).heard(), [{ type: "error", reason: "unavailable" }]);
  assert.deepEqual((await connect(s.env, joinPath("K7Q2XMW"))).heard(), [{ type: "error", reason: "unavailable" }]);
  assert.equal((await lookUp(s.env, "K7Q2XMW")).status, 503);
});

test("hosting and joining need a guest key", async () => {
  const s = server();
  assert.deepEqual((await connect(s.env, hostPath(), "1.2.3.4", "")).heard(), [{ type: "error", reason: "bad-request" }]);
  assert.deepEqual((await connect(s.env, hostPath(), "1.2.3.4", "too-short")).heard(), [{ type: "error", reason: "bad-request" }]);
  const { code } = await game(s);
  assert.deepEqual((await connect(s.env, joinPath(code), "5.6.7.8", "")).heard(), [{ type: "error", reason: "bad-request" }]);
});

test("a player who comes back takes their own seat, even in a started game: the old one goes, nobody else's", async () => {
  const s = server();
  const hostKey = guestKey();
  const host = await connect(s.env, hostPath({ seats: "3" }), "1.2.3.4", hostKey);
  const code = host.heard()[0].room as string;
  const key = guestKey();
  const first = await connect(s.env, joinPath(code), "5.6.7.8", key);
  const other = await connect(s.env, joinPath(code), "9.9.9.9");
  assert.equal(first.heard()[0].you, "m2");
  await say(s, code, host.server, { type: "state", phase: "playing" });
  // The game is full and under way, but the same player is let back in: m2's seat goes to them as m4.
  const again = await connect(s.env, joinPath(code), "5.6.7.9", key);
  assert.equal(again.heard()[0].type, "welcome");
  assert.equal(again.heard()[0].you, "m4");
  assert.deepEqual(again.heard()[0].members.map((m: { id: string }) => m.id), ["m1", "m3"]);
  assert.equal(first.server.closed, "replaced");
  const plain = (heard: Record<string, unknown>[]) => heard.slice(-2).map(({ addr: _addr, ...m }) => m);
  assert.deepEqual(plain(host.heard()), [{ type: "left", id: "m2" }, { type: "member", id: "m4", name: "Guest" }]);
  assert.deepEqual(plain(other.heard()), [{ type: "left", id: "m2" }, { type: "member", id: "m4", name: "Guest" }]);
  // The old socket closing later changes nothing: nobody hears a second leave.
  await gone(s, code, first.server);
  assert.deepEqual(plain(host.heard()).pop(), { type: "member", id: "m4", name: "Guest" });
  // The host's own key cannot join the host's game.
  assert.deepEqual((await connect(s.env, joinPath(code), "1.2.3.4", hostKey)).heard(), [{ type: "error", reason: "bad-request" }]);
  // Guest ids are never shown to players.
  const everything = JSON.stringify([host.heard(), other.heard(), again.heard()]);
  assert.ok(!everything.includes(key) && !everything.includes("guest"));
});

test("the host's game announcement reaches players who look the room up, checked and spaced out", async () => {
  const c = clock();
  const s = server({ NOW: c.NOW });
  const { host, code } = await game(s, { addr: "10.9.8.7" });
  const a = await connect(s.env, joinPath(code), "5.6.7.8");
  const announcement = Buffer.from(new Uint8Array(273).fill(7)).toString("base64url");
  // Only the host's, only a valid one: a member's, a huge one or a bad port are ignored.
  await say(s, code, a.server, { type: "beacon", port: 1001, data: announcement });
  await say(s, code, host.server, { type: "beacon", port: 1001, data: Buffer.alloc(600).toString("base64url") });
  await say(s, code, host.server, { type: "beacon", port: 70000, data: announcement });
  await say(s, code, host.server, { type: "beacon", port: 1001, data: "not base64!" });
  assert.equal((await lookUp(s.env, code)).body.room!.beacon, null);
  await say(s, code, host.server, { type: "beacon", port: 1001, data: announcement });
  assert.deepEqual((await lookUp(s.env, code)).body.room!.beacon, { port: 1001, data: announcement });
  // A second one too soon is refused; after the spacing it replaces the first.
  const next = Buffer.from(new Uint8Array(273).fill(8)).toString("base64url");
  await say(s, code, host.server, { type: "beacon", port: 1001, data: next });
  assert.deepEqual(host.last(), { type: "beacon", error: "too-soon" });
  c.now += 10_000;
  await say(s, code, host.server, { type: "beacon", port: 1001, data: next });
  const room = (await lookUp(s.env, code, COMPAT, "4.4.4.4")).body.room!;
  assert.deepEqual([room.addr, room.beacon, room.players], ["10.9.8.7", { port: 1001, data: next }, 2]);
});

test("hosting and joining need a stand-in address in 10.0.0.0/8", async () => {
  const s = server();
  for (const addr of ["", "192.168.1.5", "10.0.0.0", "10.0.0.255", "10.256.0.1", "10.01.0.1", "10.0.0.1 "]) {
    assert.deepEqual((await connect(s.env, hostPath({ addr }))).heard(), [{ type: "error", reason: "bad-request" }], addr);
  }
  const { code } = await game(s);
  assert.deepEqual((await connect(s.env, joinPath(code, { addr: "127.0.0.1" }), "5.6.7.8")).heard(), [{ type: "error", reason: "bad-request" }]);
});

test("hosting refuses a bad nickname, odd seats or mode", async () => {
  const s = server();
  for (const [extra, reason] of [
    [{ name: "" }, "bad-name"], [{ name: "<script>" }, "bad-name"], [{ name: "x".repeat(17) }, "bad-name"],
    [{ seats: "9" }, "bad-request"], [{ seats: "1" }, "bad-request"], [{ mode: "Death Match" }, "bad-request"],
    [{ compat: "" }, "bad-request"],
  ] as const) {
    const refused = await connect(s.env, hostPath(extra));
    assert.deepEqual(refused.heard(), [{ type: "error", reason }], JSON.stringify(extra));
    assert.equal(refused.server.closed, reason);
  }
});

test("a mesh of three: everyone hears who is in, and a newcomer's offers reach only their member", async () => {
  const s = server();
  const { host, code } = await game(s, { addr: "10.0.0.1" });
  const a = await connect(s.env, joinPath(code, { name: "Ann", addr: "10.0.0.2" }), "5.6.7.8");
  assert.deepEqual(a.heard(), [{
    type: "welcome", room: code, you: "m2", host: "m1", seats: 8, members: [{ id: "m1", name: "Host", addr: "10.0.0.1" }],
  }]);
  assert.deepEqual(host.last(), { type: "member", id: "m2", name: "Ann", addr: "10.0.0.2" });
  // Two members never share a stand-in address.
  assert.deepEqual((await connect(s.env, joinPath(code, { addr: "10.0.0.2" }), "7.7.7.7")).heard(), [{ type: "error", reason: "taken" }]);
  const b = await connect(s.env, joinPath(code, { name: "Bo", addr: "10.0.0.3" }), "9.9.9.9");
  assert.deepEqual(b.heard()[0].members, [{ id: "m1", name: "Host", addr: "10.0.0.1" }, { id: "m2", name: "Ann", addr: "10.0.0.2" }]);
  assert.deepEqual(host.last(), { type: "member", id: "m3", name: "Bo", addr: "10.0.0.3" });
  assert.deepEqual(a.last(), { type: "member", id: "m3", name: "Bo", addr: "10.0.0.3" });
  assert.equal((await lookUp(s.env, code)).body.room!.players, 3);

  // Bo's offer to Ann reaches Ann alone, marked from Bo; Bo cannot write as someone else.
  const data = offer([]);
  await say(s, code, b.server, { type: "signal", to: "m2", from: "m1", data });
  assert.deepEqual(a.last(), { type: "signal", from: "m3", data: { ...data, sdp: a.last().data.sdp } });
  assert.equal(host.last().type, "member");
  // To nobody, to itself, or not a signal: nothing passes.
  for (const bad of [
    { type: "signal", to: "m9", data }, { type: "signal", to: "m3", data },
    { type: "signal", to: "m2", data: { kind: "description", type: "offer", sdp: "", gen: 0 } },
    { type: "signal", to: "m2", data: { kind: "candidate", candidate: HOST_CANDIDATE, mid: "0", gen: -1 } },
    { type: "signal", to: "m2", data: { kind: "note", text: "hello" } },
  ]) {
    const before = a.heard().length;
    await say(s, code, b.server, bad);
    assert.equal(a.heard().length, before, JSON.stringify(bad));
  }
  await say(s, code, b.server, "not json");
  await say(s, code, b.server, "x".repeat(20000));
  await say(s, code, b.server, new Uint8Array([1, 0, 2, 0, 1, 9]).buffer);
  assert.equal(a.last().type, "signal");
});

test("no candidate at an address no peer can be at passes", async () => {
  const s = server();
  const { host, code } = await game(s);
  const guest = await connect(s.env, joinPath(code));
  const never = ["0.0.0.0", "127.0.0.1", "224.0.0.251", "255.255.255.255", "240.1.2.3", "::", "::1", "ff02::1",
    "::ffff:127.0.0.1", "::ffff:7f00:1", "1:2:3"];
  for (const address of never) {
    const before = host.heard().length;
    const candidate = `candidate:4 1 UDP 2122317821 ${address} 5000 typ host`;
    await say(s, code, guest.server, { type: "signal", to: "m1", data: { kind: "candidate", candidate, mid: "0", gen: 0 } });
    assert.equal(host.heard().length, before, address);
  }
  await say(s, code, guest.server, {
    type: "signal", to: "m1",
    data: offer([HOST_CANDIDATE, "candidate:7 1 UDP 1 127.0.0.1 5000 typ host", "candidate:8 1 UDP 1 ff02::1 5000 typ host"]),
  });
  const sdp = host.last().data.sdp as string;
  assert.match(sdp, /192\.168\.8\.20/);
  assert.doesNotMatch(sdp, /127\.0\.0\.1 5000|ff02::1/);
  for (const address of ["192.168.8.20", "10.1.2.3", "169.254.3.3", "2001:db8::1", "fe80::1", "::ffff:192.168.1.2"]) {
    const candidate = `candidate:4 1 UDP 2122317821 ${address} 5000 typ host`;
    await say(s, code, guest.server, { type: "signal", to: "m1", data: { kind: "candidate", candidate, mid: "0", gen: 0 } });
    assert.equal(host.last().data.candidate, candidate, address);
  }
});

test("the local tests' switch passes loopback candidates, and nothing else it would refuse", async () => {
  const s = server({ LOCAL_TEST_LOOPBACK: "allow" });
  const { host, code } = await game(s);
  const guest = await connect(s.env, joinPath(code));
  const loop = "candidate:4 1 UDP 2122317821 127.0.0.1 5000 typ host";
  await say(s, code, guest.server, { type: "signal", to: "m1", data: { kind: "candidate", candidate: loop, mid: "0", gen: 0 } });
  assert.equal(host.last().data.candidate, loop);
  const before = host.heard().length;
  for (const address of ["0.0.0.0", "224.0.0.251", "::1"]) {
    const candidate = `candidate:4 1 UDP 2122317821 ${address} 5000 typ host`;
    await say(s, code, guest.server, { type: "signal", to: "m1", data: { kind: "candidate", candidate, mid: "0", gen: 0 } });
  }
  assert.equal(host.heard().length, before);
});

test("a member leaving is heard by the others; only the host says how the game goes", async () => {
  const s = server();
  const { host, code } = await game(s);
  const a = await connect(s.env, joinPath(code), "5.6.7.8");
  const b = await connect(s.env, joinPath(code), "6.6.6.6");
  await say(s, code, a.server, { type: "state", phase: "playing" });
  assert.equal((await lookUp(s.env, code)).body.type, "room");
  await gone(s, code, a.server);
  assert.deepEqual(host.last(), { type: "left", id: "m2" });
  assert.deepEqual(b.last(), { type: "left", id: "m2" });
  assert.equal((await lookUp(s.env, code)).body.room!.players, 2);
});

test("rate limits refuse hosting, joining and lookups", async () => {
  const no = { limit: async () => ({ success: false }) };
  const s = server({ HOST_LIMIT: no, JOIN_LIMIT: no, LOOKUP_LIMIT: no });
  assert.deepEqual((await connect(s.env, hostPath())).heard(), [{ type: "error", reason: "limit" }]);
  assert.deepEqual((await connect(s.env, joinPath("K7Q2XMW"))).heard(), [{ type: "error", reason: "limit" }]);
  assert.equal((await lookUp(s.env, "K7Q2XMW")).status, 429);
});

test("a member who floods signals is cut off for the rest of its window", async () => {
  const s = server();
  const { host, code } = await game(s);
  const guest = await connect(s.env, joinPath(code));
  const data = { kind: "candidate", candidate: HOST_CANDIDATE, mid: "0", gen: 0 };
  const before = host.heard().length;
  for (let i = 0; i < SIGNAL_BUDGET + 50; i++) await say(s, code, guest.server, { type: "signal", to: "m1", data });
  assert.equal(host.heard().length - before, SIGNAL_BUDGET);
});

test("the room checks on its beat and closes when its time is up or nobody is left", async () => {
  const c = clock();
  const s = server({ NOW: c.NOW });
  const { host, code } = await game(s);
  c.now += ROOM_BEAT_MS;
  await s.room(code).alarm();
  assert.equal((await lookUp(s.env, code)).body.type, "room");
  c.now += LOBBY_LIFETIME_MS;
  await s.room(code).alarm();
  assert.deepEqual(host.last(), { type: "error", reason: "expired" });
  assert.deepEqual((await lookUp(s.env, code)).body, { type: "error", reason: "closed" });
  const second = await game(s, {}, "3.3.3.3");
  second.host.server.closed = "dropped"; // its socket went without a close event
  c.now += ROOM_BEAT_MS;
  await s.room(second.code).alarm();
  assert.deepEqual((await lookUp(s.env, second.code)).body, { type: "error", reason: "closed" });
});
