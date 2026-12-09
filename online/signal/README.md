# Online Play signalling server

A Cloudflare Worker with Durable Objects that lists public games, introduces the players of a game
to each other, and hands Private Connection players short-lived relay credentials. It never carries
game traffic, never stores or sends a player's IP address, and has no accounts, passwords or join
codes.

Deploying it, or turning on the relay, needs j's approval. j approved the Workers Free plan with
the relay off (2026-12-09); the relay stays off until j approves it.

## Where it comes from

Adapted from DW Engine's `apps/versus-signal` (MIT, copyright Indie-Modding-Games contributors; the
licence is in [LICENSE-DW-ENGINE](LICENSE-DW-ENGINE)), at commit `eb3a1c4`. Kept from it:

- the shape: a stateless Worker in front of one Durable Object per room, one for the public list
  and one for the relay's ledger;
- hibernating WebSockets, with ping and pong answered by the runtime;
- one message and a close as the answer for a client that speaks WebSocket only (`/v1/info`,
  `/v1/games`);
- per-address rate limits on hosting, joining and listing;
- relay credentials issued by the server per game, from Cloudflare's TURN key API, and the fake
  runtime its tests run on (`test/support/workers.ts`).

Changed for these games:

- a mesh of up to eight members, instead of two: a newcomer offers to every member already in;
- public games only; no join codes (a game's id is 26 random characters, never shown to players);
- Private and Direct members. A Private member's signals are rebuilt on the server to carry only
  relay addresses (`src/sdp.ts`), and only Private members get relay credentials;
- the relay ledger (`src/relay.ts`) and its watchdog, described below.

## Running it

```powershell
npm install            # wrangler, for `npm run dev` only; the server has no runtime dependencies
npm test               # node --test with type stripping (Node 22.11 or newer)
npm run dev            # http://127.0.0.1:8787, no relay
npm run dev:local-relay   # with the relay, against ../tools/local_turn.exe (start that first)
```

`wrangler` is pinned to 4.158.0, the last release that runs on Node 22.11.

## Protocol (v1)

| Request | Answer |
|---|---|
| `GET /v1/info` | `{type: "info", protocol, features, stun, status, min_build?, notice?}`; features name `relay` only when it is on, and none while paused; `stun` lists the STUN servers Direct players use; `status` is `on` or `paused` |
| `GET /v1/games?compat=KEY` | `{type: "games", games: [...]}`: open games of that version, oldest first, at most 100 |
| WebSocket `/v1/host?name&compat&mode&seats&privacy&addr` | `hosted {room, you: "m1", seats}` |
| WebSocket `/v1/join/<room>?name&compat&privacy&addr` | `welcome {room, you, host, seats, members: [{id, name, addr}]}` |

`privacy` is `private` or `direct` and has no default. `addr` is the player's stand-in address,
10.x.y.z, picked at random by its game each run: the address its game uses for itself and the
others' games see for it, so no game ever sees a real one. Two members of a room never share one
(`taken`). A listing has the room id, host's nickname, mode, players, capacity, phase, times, the
host's stand-in address and its game's announcement (`beacon {port, data}`, base64url, at most 512
bytes, or null): no real address, hashed or not.

Hosting and joining need the player's guest key in an `X-Online-Guest` header: 256 random bits
the game makes once and keeps (no account, name or password). The server keeps only
`SHA-256(ADDRESS_SECRET, "guest", key)`, cut to 16 bytes, as the member's guest id, and never
sends it. A player who joins a game they are already in (their game dropped and came back) takes
their seat back: the old one is closed with `replaced`. The host cannot rejoin their own game.

Clients must name themselves in `User-Agent`: Cloudflare turns away requests to workers.dev that
carry a library's default one, or none, before the Worker runs.

Messages a member sends: `signal {to, data}`, `relay` (asks for fresh credentials near expiry),
`state {phase, open}`, `kick {id}` and `beacon {port, data}` (host only; one each 10 seconds). Messages it hears: `member`, `left`, `signal
{from, data}`, `relay {iceServers, expiresAt}` or `relay {error}`, and `error {reason}` before the
socket closes. `data` is a description (`offer` or `answer` with a generation number) or a single
candidate line.

## Limits

| What | Limit |
|---|---|
| Hosting, joining, listing | 4 and 12 a minute, and 15 each 10 seconds, per address (Workers rate limiting, per location; a game lists every 5 seconds while its games list shows, so a few players behind one router fit) |
| Open games per address | 3 |
| Games listed | 300 |
| Members per game | 2 to 8 |
| Signals per member | 600 per 10 minutes, counted in memory |
| Message size | 16 KiB; a description 8 KiB, a candidate 512 bytes |
| Game lifetime | 3 hours in the lobby, 8 hours playing |

Addresses are only ever kept as `SHA-256(ADDRESS_SECRET, address)`, cut to 16 bytes. Without
`ADDRESS_SECRET` the server refuses everything (`unavailable`) and `/v1/info` lists no features.

## Pausing Online Play

The emergency switch, for a security problem in the game or an attack on the server. Three variables
(`wrangler.toml`, `[vars]`):

| Variable | Effect |
|---|---|
| `ONLINE_SWITCH = "off"` | Nothing is listed, hosted or joined (`paused`), and every open room closes on its next message or its 5-minute beat, which ends its game. `/v1/info` offers no features, so even builds that predate the switch stop |
| `MIN_BUILD = "N"` | Builds older than N (their `X-Online-Build` header; none is 0) are refused (`update`). Raise it with a release that fixes a hole, so copies that still have it meet nobody |
| `NOTICE = "..."` | A line the games show while paused or refused, printable ASCII, at most 160 characters |

From a phone or any browser: Cloudflare dashboard, Workers & Pages, `recomp-online-signal`, Settings,
Variables and Secrets: set `ONLINE_SWITCH` to `off` (and `NOTICE`), then Deploy. Or from this folder:
change `wrangler.toml` and `npx wrangler deploy`. A later `wrangler deploy` puts back what
`wrangler.toml` says, so change it there too. Games read the switch every 5 minutes and after every
game; Cloudflare may let a busy room keep its old settings for up to 300 seconds, so allow about 10
minutes. Copies that ignore the switch still lose the list and the rooms, so they cannot find anyone.

## Relay

Off unless `RELAY_SWITCH = "on"` in `wrangler.toml` and all of `TURN_KEY_ID`, `TURN_KEY_API_TOKEN`,
`TURN_ANALYTICS_TOKEN` and `CLOUDFLARE_ACCOUNT_ID` are set, and off if any relay setting is not a
number. It ships switched off. Games read the relay's state from `/v1/info`, so turning it on later
needs no game update. A Private player
with no relay cannot connect: the game says so. It is never moved to Direct.

A credential goes to a Private member only once its game has someone to connect to, lives 30
minutes (`RELAY_TTL_S`), and carries its own `customIdentifier` so its usage can be read alone. The
game asks for a new one in the last 10 minutes and re-dials its connections with it (libdatachannel
cannot change the credentials of a live connection). Leaving, being removed or the game ending
revokes it at once.

Before a credential goes out, the ledger checks, in order: the address is not blocked; issuing is
not stopped; this month's usage is readable (a reading is reused for 5 minutes) and under
`RELAY_STOP_GB`; fewer than `RELAY_MAX_ACTIVE` are active, fewer than `RELAY_PER_ADDRESS` for that
address, and fewer than `RELAY_MAX_DAILY` went out today.

While credentials are active, a watchdog runs every minute. It:

- revokes every credential and stops issuing for the month at `RELAY_STOP_GB`;
- revokes any credential that has relayed more than `RELAY_BURST_MB` plus `RELAY_MB_PER_MIN` for
  each minute it has lived, and blocks its address for 24 hours (an 8-player game measures about
  1.5 MB a minute per Private player);
- stops issuing after 3 missed readings, and revokes every credential after 5;
- retries revokes the API refused.

### What the relay can still cost

The watchdog lowers the cost of abuse; it does not cap it. Know these before turning the relay on:

- Cloudflare's usage analytics lag by about 30 seconds and the watchdog looks once a minute, so
  abuse runs for up to about 90 seconds before a revoke, and a revoked allocation is cut "after a
  short delay".
- One credential can hold several allocations, and Cloudflare relays 50 to 100 Mbit/s per
  allocation before it drops packets. Ten allocations on each of 64 credentials for 90 seconds is
  roughly 700 GB.
- Someone with many addresses gets 4 credentials per address and up to `RELAY_MAX_DAILY` a day; a
  revoked credential's address is blocked, a new address is not.
- The monthly stop ends issuing, but what was in flight when it tripped is billed too.
- 1,000 GB a month is free; beyond that Cloudflare bills $0.05 per GB to the account's payment
  method, if it has one. Whether the TURN service can be used with no payment method on file is
  not settled (see the proof-of-concept report): if it can, test what happens at the free limit
  before relying on it.

## Deploying

With the relay off, a deployment needs one secret:

```powershell
npx wrangler deploy
npx wrangler secret put ADDRESS_SECRET          # any long random string; keep no copy
```

To turn the relay on later (only with j's approval), also:

```powershell
npx wrangler secret put TURN_KEY_ID
npx wrangler secret put TURN_KEY_API_TOKEN
npx wrangler secret put TURN_ANALYTICS_TOKEN    # an API token with Account Analytics: Read
npx wrangler secret put CLOUDFLARE_ACCOUNT_ID
# then RELAY_SWITCH = "on" in wrangler.toml, and:
npx wrangler deploy
```

Durable Objects with SQLite storage run on the Workers Free plan (100,000 requests a day). Confirm
the rate limiting binding is available on the account's plan before deploying: without it the
Worker applies no per-address rate limit (the other limits stay).
