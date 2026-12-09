// Room and credential ids, and the protocol's version. Replaces DW Engine's four-character room codes
// (codes.ts): a room id is 128 random bits that the game passes around itself. No player ever sees,
// types or shares one, so there are no join codes (j, 2026-12-08), and nobody can guess a room.

export const PROTOCOL = "v1";

const BASE32 = "abcdefghijklmnopqrstuvwxyz234567";

type Random = (values: Uint8Array) => Uint8Array;
const systemRandom: Random = (values) => crypto.getRandomValues(values);

/** `bytes` random bytes as lower-case base32 without padding. */
function randomBase32(bytes: number, random: Random): string {
  const data = random(new Uint8Array(bytes));
  let out = "";
  let buffer = 0;
  let bits = 0;
  for (const byte of data) {
    buffer = ((buffer << 8) | byte) & 0xffff;
    bits += 8;
    while (bits >= 5) {
      out += BASE32[(buffer >>> (bits - 5)) & 31];
      bits -= 5;
    }
  }
  if (bits > 0) out += BASE32[(buffer << (5 - bits)) & 31];
  return out;
}

/** A new room id: 26 characters, 128 random bits. */
export function newRoomId(random: Random = systemRandom): string {
  return randomBase32(16, random);
}

export function validRoomId(id: string): boolean {
  return /^[a-z2-7]{26}$/.test(id);
}

/** A relay credential's own id (its customIdentifier in Cloudflare's analytics): 80 random bits. */
export function newCredentialId(random: Random = systemRandom): string {
  return `r${randomBase32(10, random)}`;
}

/** A member's tag in its room: m1 is the host, then m2, m3... in the order they came in. */
export function validMemberTag(tag: unknown): tag is string {
  return typeof tag === "string" && /^m[1-9][0-9]{0,2}$/.test(tag);
}
