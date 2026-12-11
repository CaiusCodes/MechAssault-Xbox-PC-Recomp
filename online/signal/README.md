# Online Play signalling server

A Cloudflare Worker with Durable Objects that finds a game by its code and introduces its players to
each other. Games are by invitation only: there is no public list, no matchmaking and no relay. It
never carries game traffic, never stores or sends a player's IP address, and has no accounts,
usernames or passwords.

Deploying it needs j's approval. j approved the Workers Free plan (2026-12-09) and invitation codes in
place of the public list and the relay (2026-12-10). The public list and the relay are kept, unused,
on the local branch `archive/online-public-list-relay`.

## Where it comes from

Adapted from DW Engine's `apps/versus-signal` (MIT, copyright Indie-Modding-Games contributors; the
licence is in [LICENSE-DW-ENGINE](LICENSE-DW-ENGINE)), at commit `eb3a1c4`. Kept from it:

- the shape: a stateless Worker in front of one Durable Object per room;
- hibernating WebSockets, with ping and pong answered by the runtime;
- one message and a close as the answer for a client that speaks WebSocket only;
- per-address rate limits on hosting, joining and looking up codes, and the fake runtime its tests
  run on (`test/support/workers.ts`).

Changed for these games:

- a room is found by a seven-character code, named by the room's Durable Object, instead of a list;
- a mesh of up to eight members, instead of two: a newcomer offers to every member already in;
- the game's own announcement (its System Link search answer) is kept by the room, so a player with
  the code sees that one game in the game's own games list.

## Running it

```powershell
npm install            # wrangler, for `npm run dev` only; the server has no runtime dependencies
npm test               # node --test with type stripping (Node 22.11 or newer)
npm run dev            # http://127.0.0.1:8787
```

`wrangler` is pinned to 4.158.0, the last release that runs on Node 22.11. For two copies of the game
on one PC, add `--var LOCAL_TEST_LOOPBACK:allow STUN:none`: members may then offer 127.0.0.1
candidates (refused otherwise), and no public STUN server is asked.

## Room codes

Seven characters from `23456789ABCDEFGHJKMNPQRSTVWXYZ`: digits and capitals without 0, 1, I, L, O
and U, which are easy to misread or mistype. That is 30^7, about 21.9 billion codes, drawn from
`crypto.getRandomValues` without bias (`src/ids.ts`). A host's request tries up to four codes;
one already in use, or closed less than 6 hours ago, is skipped.

A code is an invitation, not a password. It lets its holder ask to join; it does not replace the
encrypted, authenticated connection the players then make, or the game's own checks of what arrives
on it. Guessing: with a thousand rooms open at once and 10 lookups a minute from an address, a
script finds a room about once in 1,500 days (about four years) per address; with six characters
it was once in 50 days (j, 2026-12-10: seven). Many addresses find one sooner, in proportion.

A code stops working when its host leaves Staging, the host's game ends its session, or the room
runs out of time (3 hours in the lobby, 8 hours playing). For 6 hours after, the code answers
`closed` ("This game session is no longer available.") and is not given to another room.

## Protocol (v1)

| Request | Answer |
|---|---|
| `GET /v1/info` | `{type: "info", protocol, features, code_length, stun, status, min_build?, notice?}`; features are `codes` and `mesh`, none while paused; `stun` lists the STUN servers players use; `status` is `on` or `paused` |
| `GET /v1/rooms/<code>?compat=KEY` | `{type: "room", room: {id, addr, players, capacity, beacon}}`, or `{type: "error", reason}` (404 `no-room`, 409 for the rest) |
| WebSocket `/v1/host?name&compat&mode&seats&addr` | `hosted {room: <code>, you: "m1", seats}` |
| WebSocket `/v1/join/<code>?name&compat&addr` | `welcome {room, you, host, seats, members: [{id, name, addr}]}` |

There is no route that lists rooms. A lookup gives only what the game's own games list shows for a
System Link game: the host's stand-in address, the number of players and seats, and the game's
announcement. `addr` is the player's stand-in address, 10.x.y.z, picked at random by its game each
run: the address its game uses for itself and the others' games see for it, so no game ever sees a
real one. Two members of a room never share one (`taken`).

Why a lookup or a join is turned away: `no-room`, `closed`, `full`, `started` (the host's game is
under way: no joining mid-match), `version` (another version of the game or other downloadable
content), `limit`, `paused`, `update`, `bad-request`. The game shows each in its own words.

Hosting and joining need the player's guest key in an `X-Online-Guest` header: 256 random bits
the game makes once and keeps (no account, name or password). The server keeps only
`SHA-256(ADDRESS_SECRET, "guest", key)`, cut to 16 bytes, as the member's guest id, and never
sends it. A player who joins a game they are already in (their game dropped and came back) takes
their seat back, even once it has started: the old one is closed with `replaced`. The host cannot
rejoin their own game.

Clients must name themselves in `User-Agent`: Cloudflare turns away requests to workers.dev that
carry a library's default one, or none, before the Worker runs.

Messages a member sends: `signal {to, data}`; the host also `state {phase}` (`lobby` or `playing`)
and `beacon {port, data}` (one each 10 seconds). Messages it hears: `member`, `left`, `signal
{from, data}`, and `error {reason}` before the socket closes. `data` is a description (`offer` or
`answer` with a generation number) or a single candidate line. A candidate that names a loopback,
multicast, broadcast or unspecified address is dropped by the server, and by the game.

## Limits

| What | Limit |
|---|---|
| Hosting, joining, looking up a code | 4, 12 and 10 a minute per address (Workers rate limiting, per location: approximate) |
| Members per game | 2 to 8 |
| Signals per member | 600 per 10 minutes, counted in memory |
| Message size | 16 KiB; a description 8 KiB, a candidate 512 bytes |
| Game lifetime | 3 hours in the lobby, 8 hours playing; a closed code is kept 6 hours |

Addresses are only ever kept as `SHA-256(ADDRESS_SECRET, address)`, cut to 16 bytes, and only for
the rate limits. Without `ADDRESS_SECRET` the server refuses everything (`unavailable`) and
`/v1/info` lists no features.

## Pausing Online Play

The emergency switch, for a security problem in the game or an attack on the server. Three variables
(`wrangler.toml`, `[vars]`):

| Variable | Effect |
|---|---|
| `ONLINE_SWITCH = "off"` | Nothing is looked up, hosted or joined (`paused`), and every open room closes on its next message or its 10-minute beat, which ends its game. `/v1/info` offers no features, so even builds that predate the switch stop |
| `MIN_BUILD = "N"` | Builds older than N (their `X-Online-Build` header; none is 0) are refused (`update`). Raise it with a release that fixes a hole, so copies that still have it meet nobody |
| `NOTICE = "..."` | A line the games show while paused or refused, printable ASCII, at most 160 characters |

From a phone or any browser: Cloudflare dashboard, Workers & Pages, `recomp-online-signal`, Settings,
Variables and Secrets: set `ONLINE_SWITCH` to `off` (and `NOTICE`), then Deploy. Or from this folder:
change `wrangler.toml` and `npx wrangler deploy`. A later `wrangler deploy` puts back what
`wrangler.toml` says, so change it there too. Cloudflare may let a busy room keep its old settings
for up to 300 seconds, so allow about 10 minutes. Copies that ignore the switch still lose the
rooms, so they cannot find anyone.

## Deploying

A deployment needs one secret:

```powershell
npx wrangler deploy
npx wrangler secret put ADDRESS_SECRET          # any long random string; keep no copy
```

Durable Objects with SQLite storage run on the Workers Free plan (100,000 requests a day; each
lookup, host or join is one request to the Worker and one to a room). Confirm the rate limiting
binding is available on the account's plan before deploying: without it the Worker applies no
per-address rate limit (the other limits stay).
