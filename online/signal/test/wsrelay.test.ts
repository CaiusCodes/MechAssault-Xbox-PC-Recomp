// The room's own relay (wsrelay.ts, room.ts #relay): frames, who may reach whom, the per-member
// allowance and the daily budget. Made-up payloads only.
import { test } from "node:test";
import assert from "node:assert/strict";
import worker from "../src/worker.ts";
import {
  buildFrame, parseFrame, RELAY_AFTER_FULL, RELAY_FLOOD_FRAMES, RELAY_MAX_DATAGRAM, RELAY_MAX_PER_FRAME, RELAY_VERSION,
} from "../src/wsrelay.ts";
import { connect, hostPath, joinPath, say, server } from "./support/workers.ts";

const bytes = (...values: number[]) => new Uint8Array(values);

function clock(start = Date.UTC(2026, 11, 10, 5, 0, 0)) {
  const c = { now: start, NOW: () => c.now };
  return c;
}

const KEY1 = "a".repeat(42) + "A", KEY2 = "b".repeat(42) + "E", KEY3 = "c".repeat(42) + "8";

async function relayGame(extra: Record<string, unknown> = {}) {
  const c = clock();
  const s = server({ WS_RELAY: "on", NOW: c.NOW, ...extra } as never);
  const host = await connect(s.env, hostPath({ privacy: "direct", key: KEY1 }));
  const id = host.heard()[0].room as string;
  const priv = await connect(s.env, joinPath(id, { privacy: "private", key: KEY2 }));
  const direct = await connect(s.env, joinPath(id, { privacy: "direct", key: KEY3 }));
  return { c, s, id, host, priv, direct };
}

test("a frame parses only exactly: version, entries within limits, nothing left over", () => {
  const frame = buildFrame([{ member: 2, data: bytes(1, 2, 3) }, { member: 300, data: bytes(9) }]);
  assert.deepEqual([...frame], [RELAY_VERSION, 0, 2, 0, 3, 1, 2, 3, 1, 44, 0, 1, 9]);
  const back = parseFrame(frame)!;
  assert.deepEqual(back.map((e) => [e.member, [...e.data]]), [[2, [1, 2, 3]], [300, [9]]]);
  for (const bad of [
    bytes(), bytes(RELAY_VERSION), bytes(2, 0, 2, 0, 1, 7), // empty, no entry, another version
    bytes(RELAY_VERSION, 0, 2, 0, 2, 7), // shorter than it says
    bytes(RELAY_VERSION, 0, 2, 0, 1, 7, 0), // a byte left over
    bytes(RELAY_VERSION, 0, 2, 0, 0), // an empty datagram
    bytes(RELAY_VERSION, 0, 0, 0, 1, 7), bytes(RELAY_VERSION, 3, 232, 0, 1, 7), // member 0 and 1000
  ]) {
    assert.equal(parseFrame(bad), null, [...bad].join(","));
  }
  const big = new Uint8Array(RELAY_MAX_DATAGRAM + 1);
  assert.equal(parseFrame(buildFrame([{ member: 2, data: big }])), null);
  assert.notEqual(parseFrame(buildFrame([{ member: 2, data: big.subarray(1) }])), null);
  const many = Array.from({ length: RELAY_MAX_PER_FRAME + 1 }, () => ({ member: 2, data: bytes(1) }));
  assert.equal(parseFrame(buildFrame(many)), null);
  assert.notEqual(parseFrame(buildFrame(many.slice(1))), null);
});

test("with the room's relay on, a pair with a Private member hears 'relay', runs no WebRTC and gets no TURN", async () => {
  const { s, id, host, priv, direct } = await relayGame();
  // each hears the relay keys of the members it reaches through the room, and only those
  assert.deepEqual(priv.heard()[0].members.map((m: { via: string; key?: string }) => [m.via, m.key]), [["relay", KEY1]]);
  assert.deepEqual(direct.heard()[0].members.map((m: { id: string; via: string; key?: string }) => [m.id, m.via, m.key]),
    [["m1", "direct", undefined], ["m2", "relay", KEY2]]);
  assert.deepEqual(host.heard().filter((m) => m.type === "member").map((m) => [m.id, m.via, m.key]),
    [["m2", "relay", KEY2], ["m3", "direct", undefined]]);
  assert.deepEqual(priv.heard().filter((m) => m.type === "member").map((m) => [m.id, m.via, m.key]),
    [["m3", "relay", KEY3]]);
  assert.equal(priv.heard().some((m) => m.type === "relay"), false); // no TURN credentials
  // signals between a relayed pair are refused both ways; a Direct pair's still pass
  const description = { kind: "description", type: "offer", sdp: "v=0\r\na=mid:0\r\n", gen: 0 };
  const before = host.heard().length;
  await say(s, id, priv.server, { type: "signal", to: "m1", data: description });
  await say(s, id, direct.server, { type: "signal", to: "m2", data: description });
  assert.equal(host.heard().length, before);
  assert.equal(priv.heard().some((m) => m.type === "signal"), false);
  await say(s, id, direct.server, { type: "signal", to: "m1", data: description });
  assert.equal(host.last().type, "signal");
  const info = await (await worker.fetch(new Request("https://signal.test/v1/info"), s.env)).json() as { features: string[] };
  assert.ok(info.features.includes("ws-relay"));
});

test("a frame reaches the members it names that the sender may reach, stamped with the sender's own number", async () => {
  const { s, id, host, priv, direct } = await relayGame();
  // from the Private member (m2) to the host (m1), itself, a Direct member (m3: also relayed) and nobody (m9)
  await say(s, id, priv.server, buildFrame([
    { member: 1, data: bytes(10, 11) }, { member: 2, data: bytes(12) }, { member: 3, data: bytes(13) },
    { member: 9, data: bytes(14) }, { member: 1, data: bytes(15) },
  ]));
  assert.equal(host.frames().length, 1);
  assert.deepEqual(parseFrame(host.frames()[0])!.map((e) => [e.member, [...e.data]]), [[2, [10, 11]], [2, [15]]]);
  assert.deepEqual(parseFrame(direct.frames()[0])!.map((e) => [e.member, [...e.data]]), [[2, [13]]]);
  assert.equal(priv.frames().length, 0);
  // a Direct pair (m1 and m3) does not go through the room
  await say(s, id, host.server, buildFrame([{ member: 3, data: bytes(1) }, { member: 2, data: bytes(2) }]));
  assert.equal(direct.frames().length, 1);
  assert.deepEqual(parseFrame(priv.frames()[0])!.map((e) => [e.member, [...e.data]]), [[1, [2]]]);
  // a frame that does not parse goes nowhere
  await say(s, id, priv.server, bytes(RELAY_VERSION, 0, 1, 0, 5, 1));
  assert.equal(host.frames().length, 1);
});

test("a relay key that is not one is refused; none at all is allowed", async () => {
  const s = server({ WS_RELAY: "on" } as never);
  for (const key of ["short", "a".repeat(43), "a".repeat(42) + "B", "a".repeat(42) + "+", KEY1 + "A"]) {
    const refused = await connect(s.env, hostPath({ key }));
    assert.equal(refused.last().reason, "bad-request", key);
  }
  const host = await connect(s.env, hostPath({ privacy: "direct" }));
  assert.equal(host.heard()[0].type, "hosted");
});

test("with the room's relay off, frames go nowhere and members hear no 'via'", async () => {
  const s = server();
  const host = await connect(s.env, hostPath({ privacy: "direct" }));
  const id = host.heard()[0].room as string;
  const priv = await connect(s.env, joinPath(id, { privacy: "private" }));
  assert.equal("via" in priv.heard()[0].members[0], false);
  await say(s, id, priv.server, buildFrame([{ member: 1, data: bytes(1) }]));
  assert.equal(host.frames().length, 0);
});

test("a member that floods frames is cut off; one within its allowance is not", async () => {
  const { c, s, id, host, priv } = await relayGame();
  const frame = buildFrame([{ member: 1, data: bytes(1) }]);
  for (let i = 0; i < 300; i++) {
    c.now += 10; // 100 frames a second: fine
    await say(s, id, priv.server, frame);
  }
  assert.equal(priv.server.closed, null);
  assert.equal(host.frames().length, 300);
  for (let i = 0; i <= RELAY_FLOOD_FRAMES; i++) await say(s, id, priv.server, frame);
  assert.equal(priv.server.closed, "flood");
  assert.deepEqual(host.heard().filter((m) => m.type === "left").map((m) => m.id), ["m2"]);
});

test("the day's relay budget: members hear the relay is full, frames stop, one that keeps sending is cut off", async () => {
  const { c, s, id, host, priv } = await relayGame({ WS_RELAY_DAILY_FRAMES: "1500" });
  const frame = buildFrame([{ member: 1, data: bytes(1) }]);
  const send = async (n: number) => {
    for (let i = 0; i < n; i++) {
      c.now += 10;
      await say(s, id, priv.server, frame);
    }
  };
  await send(1999);
  assert.equal(host.frames().length, 1999);
  assert.equal(priv.heard().some((m) => m.type === "relay"), false);
  await send(1); // the second report: 2,000 of 1,500
  assert.deepEqual(priv.last(), { type: "relay", state: "full" });
  assert.deepEqual(host.last(), { type: "relay", state: "full" });
  assert.equal(host.frames().length, 1999);
  await send(RELAY_AFTER_FULL);
  assert.equal(priv.server.closed, null);
  await send(1);
  assert.equal(priv.server.closed, "relay-full");
  // the next UTC day starts a new budget for a new room
  c.now += 24 * 60 * 60 * 1000;
  const h2 = await connect(s.env, hostPath({ privacy: "direct" }));
  const id2 = h2.heard()[0].room as string;
  const p2 = await connect(s.env, joinPath(id2, { privacy: "private" }));
  await say(s, id2, p2.server, frame);
  assert.equal(h2.frames().length, 1);
});
