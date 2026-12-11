// Room codes, member tags and the protocol's version. Online Play is by invitation only (j, 2026-12-10): there is no
// public list, and a room is found by its code alone. The host's game shows the code in its Staging screen and the host
// gives it to the players they invite, who type it in the game's own keyboard screen.
//
// A code is an invitation, not a password: it only lets a game ask to join. The room still checks each member (guest
// key, compatibility, seats, the game not yet started), and everything the players send each other goes over their
// own authenticated, encrypted connections, which the games' own checks see first.

export const PROTOCOL = "v1";

/** A code's characters: 2 to 9 and the capital letters but I, L, O and U, so nothing reads as 0, 1, I, L, O or V. */
export const CODE_ALPHABET = "23456789ABCDEFGHJKMNPQRSTVWXYZ";
/** A code's length: 30^6, about 729 million codes, against lookups limited per address (worker.ts). */
export const CODE_LENGTH = 7;

type Random = (values: Uint8Array) => Uint8Array;
const systemRandom: Random = (values) => crypto.getRandomValues(values);

/** A new room code from the system's cryptographic random source, every character equally likely. */
export function newRoomCode(random: Random = systemRandom): string {
  const n = CODE_ALPHABET.length;
  const below = 256 - (256 % n); // bytes from here up would favour the first characters: dropped
  let code = "";
  while (code.length < CODE_LENGTH) {
    for (const byte of random(new Uint8Array(16))) {
      if (byte < below && code.length < CODE_LENGTH) code += CODE_ALPHABET[byte % n];
    }
  }
  return code;
}

export function validRoomCode(code: unknown): code is string {
  return typeof code === "string" && new RegExp(`^[${CODE_ALPHABET}]{${CODE_LENGTH}}$`).test(code);
}

/** A code as a player typed it: lower case taken as upper case; null when it cannot be a code. */
export function roomCodeOf(text: string): string | null {
  const code = text.trim().toUpperCase();
  return validRoomCode(code) ? code : null;
}

/** A member's tag in its room: m1 is the host, then m2, m3... in the order they came in. */
export function validMemberTag(tag: unknown): tag is string {
  return typeof tag === "string" && /^m[1-9][0-9]{0,2}$/.test(tag);
}
