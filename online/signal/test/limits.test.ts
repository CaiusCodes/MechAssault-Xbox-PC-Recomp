// Address handling for limits and candidates (limits.ts, sdp.ts): made-up addresses only.
import { test } from "node:test";
import assert from "node:assert/strict";
import { addressKey, ipv4Bytes, ipv6Bytes, limitedAddress } from "../src/limits.ts";
import { neverAPeer } from "../src/sdp.ts";

test("an IPv6 caller is counted by its /64, an IPv4 caller by its whole address", async () => {
  assert.equal(limitedAddress("203.0.113.9"), "203.0.113.9");
  assert.equal(limitedAddress("2001:db8:1:2:aaaa:bbbb:cccc:dddd"), "2001:db8:1:2::/64");
  assert.equal(limitedAddress("2001:DB8:1:2::1"), "2001:db8:1:2::/64");
  assert.equal(limitedAddress("2001:db8::1"), "2001:db8:0:0::/64");
  assert.equal(limitedAddress("local"), "local"); // the dev server's stand-in for a missing header
  const a = await addressKey("2001:db8:1:2:aaaa::1", "s");
  assert.equal(a, await addressKey("2001:db8:1:2:ffff:eeee:dddd:cccc", "s"));
  assert.notEqual(a, await addressKey("2001:db8:1:3::1", "s"));
  assert.notEqual(await addressKey("203.0.113.9", "s"), await addressKey("203.0.113.10", "s"));
});

test("address parsing takes only well-formed addresses", () => {
  assert.deepEqual(ipv4Bytes("10.0.0.255"), [10, 0, 0, 255]);
  for (const bad of ["10.0.0.256", "10.0.0", "010.0.0.1", "1.2.3.4.5", "a.b.c.d", ""]) assert.equal(ipv4Bytes(bad), null, bad);
  assert.deepEqual(ipv6Bytes("::ffff:1.2.3.4")?.slice(10), [255, 255, 1, 2, 3, 4]);
  assert.equal(ipv6Bytes("::")?.every((b) => b === 0), true);
  for (const bad of ["1:2:3", "1::2::3", "12345::1", "::ffff:1.2.3", "g::1", "1:2:3:4:5:6:7:8:9"]) {
    assert.equal(ipv6Bytes(bad), null, bad);
  }
});

test("addresses no peer can be at", () => {
  for (const never of ["0.0.0.0", "127.0.0.1", "224.0.0.251", "240.0.0.1", "255.255.255.255", "::", "::1", "ff02::1",
    "::ffff:127.0.0.1", "::ffff:7f00:1", "abcd.local", "1:2:3"]) {
    assert.equal(neverAPeer(never), true, never);
  }
  for (const peer of ["1.2.3.4", "10.0.0.1", "192.168.8.20", "169.254.3.3", "2001:db8::1", "fe80::1", "fd00::5",
    "::ffff:192.168.1.2"]) {
    assert.equal(neverAPeer(peer), false, peer);
  }
});
