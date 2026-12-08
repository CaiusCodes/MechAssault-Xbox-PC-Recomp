# MechAssault PC online game list

The game's Multiplayer > Online Play finds games hosted over the internet through this small list service. It only
points PCs at each other: each Online Play host checks in every 5 seconds while it hosts and hears who is searching,
and an Online Play search fetches the list. The game's own System Link screens do the rest, as on a LAN. Matches run
between the players' PCs; nothing of the game goes through the service, and it keeps no accounts and stores nothing.
Games hosted from System Link are never listed.

It runs on Cloudflare Workers' free plan (100,000 requests a day: enough for a few hosts all day, or many evening
sessions), with no server to rent or maintain.

## Put it online (once)

1. Make a free Cloudflare account at https://dash.cloudflare.com/sign-up (an email address; no card for the free plan).
2. Install Node.js (https://nodejs.org, the LTS installer) if this PC does not have it.
3. In this folder, run:

   ```
   npx wrangler login
   npx wrangler deploy
   ```

   `login` opens the browser to allow the deploy; `deploy` prints the service's address, such as
   `https://mechassault-lobby.<your-account>.workers.dev`.
4. Put that address in `kDefaultLobby` in `sdk/runtime/xdk/online.cpp` and rebuild, so every copy of the game uses
   it. (A player can also point their copy elsewhere with `lobby_url = "..."` in `resources\settings\settings.toml`.)

Cloudflare's dashboard shows the requests per day under Workers & Pages > mechassault-lobby.

## API

Plain text, described at the top of `worker.js`: `POST /v1/host`, `POST /v1/unhost` and `GET /v1/list`, each with
`game` and `ver`; games of another `ver` are not listed to each other.

## What players need

- **Usually nothing.** Each PC asks two public STUN servers (stun.l.google.com, stun.cloudflare.com) from the game's
  own ports how its router maps them, and the list passes that on, so host and joiner send to each other first (UDP
  hole punching); most home routers then let the other's packets in. The game also opens UDP 21000 to 21002 on routers
  with UPnP while it hosts or searches, and closes them a minute after. Windows Firewall asks once to let MechAssault
  through.
- A router that gives every destination its own port (some mobile and carrier connections) can't be punched through:
  the log says so, and that player needs UPnP, forwarded ports or a virtual LAN (Radmin VPN, ZeroTier, Tailscale).
- The switch is "Online games" on the setup screen (`online_games` in settings.toml), on by default: it shows Online
  Play in the Multiplayer menu, once `kDefaultLobby` (or `lobby_url`) names a list service.

## Testing on one PC

`local_lobby.py` is a stand-in with the same API that also lists the loopback addresses of copies started with
`--instance N`:

```
python tools/lobby/local_lobby.py 8787
```

then `lobby_url = "http://127.0.0.1:8787"` in the dev build's settings.toml, and `XBE_NO_LAN=1` so the copies hear
each other's searches only through the list (scripts/run2.ps1 with the System Link pad scripts).
