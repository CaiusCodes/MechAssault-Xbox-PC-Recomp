"""Free plan capacity of a Durable Object WebSocket relay for a full-mesh game (MechAssault's System Link).

python -I online/tools/relay_capacity.py [--rate 20] [--relayed 1.0]

Every PC sends its state to every other PC: (N - 1) datagrams per update each. Unbatched, each datagram is one
incoming WebSocket message to the relay; batched, a PC's datagrams of one update go in one message. Incoming
messages are billed as requests at 20:1, outgoing ones are free. The Free plan's Durable Object allowance is
100,000 requests and 13,000 GB-s of duration a day, per account (every Worker and Durable Object of the
account shares it; a second deployment is not a second allowance). Figures from
https://developers.cloudflare.com/durable-objects/platform/pricing/ (read 2026-12-10).

These are estimates from the model below, not measurements of a deployed relay.
"""
import argparse

DAILY_REQUESTS = 100_000
DAILY_GB_S = 13_000
MESSAGES_PER_REQUEST = 20
OBJECT_GB = 0.128          # a Durable Object is billed at 128 MB while awake
SOFT_LIMIT_PER_OBJECT = 1000  # requests a second one object takes before "overloaded" (limits page)

# signalling and matchmaking per match (worker.ts, room.ts, online.cpp), as Durable Object requests: each
# player's room socket (1), its relay socket if separate (0 here: the room's own socket carries the relay),
# about 12 signalling messages per pair (offer, answer, candidates; at 20:1), directory publishes on each join
# and state change (about 2 per player), a beacon publish per 10 s in the lobby (3 minutes: 18), the room's
# alarm every 5 minutes. Browsing: a searching PC lists every 5 s (1 Worker and 1 Directory request).
def signalling_requests(n, minutes):
    pairs = n * (n - 1) / 2
    return n + pairs * 12 / MESSAGES_PER_REQUEST + 2 * n + 18 + minutes / 5


def per_second(n, rate, batched, relayed):
    """Incoming relay messages a second for one match, and the requests they cost."""
    if batched:
        messages = n * rate * (1 if relayed > 0 else 0)
    else:
        messages = n * (n - 1) * rate * relayed
    return messages, messages / MESSAGES_PER_REQUEST


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--rate", type=float, default=20, help="updates a second each PC sends (20 with the 20 Hz fix)")
    ap.add_argument("--relayed", type=float, default=1.0,
                    help="share of the pairs that go through the relay (1.0: everyone Private)")
    ap.add_argument("--match-minutes", type=float, default=10)
    ap.add_argument("--reserve", type=float, default=0.25, help="share of the daily requests kept for matchmaking")
    a = ap.parse_args()
    budget = DAILY_REQUESTS * (1 - a.reserve)
    print(f"{a.rate:g} updates/s, {a.relayed:.0%} of pairs relayed, {a.reserve:.0%} of {DAILY_REQUESTS:,} daily "
          f"requests kept for matchmaking, {a.match_minutes:g}-minute matches")
    print(f"{'players':>7} {'batched':>7} {'msgs/s':>7} {'req/s':>6} {'relay h/day':>11} {'matches/day':>11} "
          f"{'GB-s h/day':>10} {'object load':>11}")
    for n in (2, 4, 8):
        for batched in (False, True):
            msgs, req = per_second(n, a.rate, batched, a.relayed)
            match_req = req * a.match_minutes * 60 + signalling_requests(n, a.match_minutes)
            hours = budget / req / 3600 if req else float("inf")
            matches = budget / match_req
            gb_hours = DAILY_GB_S / OBJECT_GB / 3600  # one awake relay object for this many hours a day
            load = f"{msgs / SOFT_LIMIT_PER_OBJECT:.0%}"
            print(f"{n:>7} {'yes' if batched else 'no':>7} {msgs:>7.0f} {req:>6.1f} {hours:>11.1f} {matches:>11.0f} "
                  f"{gb_hours:>10.1f} {load:>11}")


if __name__ == "__main__":
    main()
