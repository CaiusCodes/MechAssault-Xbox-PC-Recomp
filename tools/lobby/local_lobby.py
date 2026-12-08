#!/usr/bin/env python3
"""A stand-in for the Cloudflare Worker (worker.js), same API, for tests on one PC: copies of the game started with
--instance N list their games at 127.0.0.N, which the real service refuses as private addresses, so this one takes any.
python tools/lobby/local_lobby.py [port, default 8787] [--code XXXX] [--codes-only]; then
lobby_url = "http://127.0.0.1:8787" in settings.toml. --code gives every host that join code (so a test's settings can
carry it before the host has one); --codes-only lists no games, so a copy finds a game only by its code."""
import re, secrets, sys, threading, time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse

HOST_TTL, SEARCH_TTL = 20.0, 15.0
CODE_LETTERS = 'ACDEFHJKMNPQRTVWXY3479'
hosts = {}      # (game, "ip:port") -> {ver, seen, code, maps}
codes = {}      # (game, code) -> "ip:port"
searchers = {}  # (game, "ip:port") -> {ver, seen, maps}
lock = threading.Lock()
ADDR = re.compile(r'\d{1,3}(\.\d{1,3}){3}:\d{1,5}')
MAPS = re.compile(r'\d{1,5}:\d{1,5}(,\d{1,5}:\d{1,5}){0,3}')
CODE = re.compile(f'[{CODE_LETTERS}]{{4}}')
FIXED = sys.argv[sys.argv.index('--code') + 1].upper() if '--code' in sys.argv else None
CODES_ONLY = '--codes-only' in sys.argv


def line(word, key, maps):
    return f'{word} {key}{" " + maps if maps else ""}\n'


def drop(game, key):
    h = hosts.pop((game, key), None)
    if h and codes.get((game, h['code'])) == key:
        del codes[(game, h['code'])]


class Handler(BaseHTTPRequestHandler):
    def reply(self, status, body):
        data = body.encode()
        self.send_response(status)
        self.send_header('content-type', 'text/plain; charset=utf-8')
        self.send_header('content-length', str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def handle_any(self, method):
        url = urlparse(self.path)
        q = {k: v[0] for k, v in parse_qs(url.query).items()}
        game, ver, seen = q.get('game', ''), q.get('ver', ''), self.client_address[0]
        if not re.fullmatch(r'[a-z0-9]{1,16}', game) or not ver:
            return self.reply(400, 'bad game\n')
        addr = q.get('addr', '')
        if addr and not ADDR.fullmatch(addr):
            return self.reply(400, 'bad addr\n')
        maps = q.get('maps', '') if MAPS.fullmatch(q.get('maps', '')) else ''
        now = time.time()
        with lock:
            for k in [k for k, h in hosts.items() if now - h['seen'] > HOST_TTL]:
                drop(*k)
            for k in [k for k, s in searchers.items() if now - s['seen'] > SEARCH_TTL]:
                del searchers[k]

            def search():
                if addr:
                    if (game, addr) not in searchers:
                        print(f'searcher {addr} {maps} ({ver})', flush=True)
                    searchers[(game, addr)] = {'ver': ver, 'seen': now, 'maps': maps}

            if url.path == '/v1/list' and method == 'GET':
                search()
                out = f'you {seen}\n'
                if not CODES_ONLY:
                    out += ''.join(line('host', a, h['maps']) for (g, a), h in hosts.items() if g == game and h['ver'] == ver)
                return self.reply(200, out)
            if url.path == '/v1/join' and method == 'GET':
                code = q.get('code', '').upper()
                key = codes.get((game, code)) if CODE.fullmatch(code) else None
                h = hosts.get((game, key)) if key else None
                if not h or h['ver'] != ver:
                    return self.reply(404, 'no game\n')
                search()
                print(f'join {code} -> {key}', flush=True)
                return self.reply(200, f'you {seen}\n' + line('host', key, h['maps']))
            if not addr:
                return self.reply(400, 'bad addr\n')
            if url.path == '/v1/host' and method == 'POST':
                h = hosts.get((game, addr))
                if not h:
                    want = FIXED or q.get('code', '').upper()
                    code = want if CODE.fullmatch(want) and (game, want) not in codes else None
                    while not code or (game, code) in codes:
                        code = ''.join(secrets.choice(CODE_LETTERS) for _ in range(4))
                    h = hosts[(game, addr)] = {'code': code}
                    codes[(game, code)] = addr
                    print(f'host {addr} {maps} code {code} ({ver})', flush=True)
                h.update(ver=ver, seen=now, maps=maps)
                out = f'ok {seen}\ncode {h["code"]}\n' + ''.join(
                    line('searcher', a, s['maps']) for (g, a), s in searchers.items()
                    if g == game and s['ver'] == ver and a != addr)
                return self.reply(200, out)
            if url.path == '/v1/unhost' and method == 'POST':
                drop(game, addr)
                print(f'unhost {addr}', flush=True)
                return self.reply(200, f'ok {seen}\n')
        self.reply(404, 'not found\n')

    def do_GET(self):
        self.handle_any('GET')

    def do_POST(self):
        self.handle_any('POST')

    def log_message(self, *args):
        pass


if __name__ == '__main__':
    args = [a for i, a in enumerate(sys.argv[1:], 1) if not a.startswith('--') and sys.argv[i - 1] != '--code']
    port = int(args[0]) if args else 8787
    print(f'local lobby on http://127.0.0.1:{port}' + (f', every code {FIXED}' if FIXED else '') +
          (', codes only' if CODES_ONLY else ''), flush=True)
    ThreadingHTTPServer(('127.0.0.1', port), Handler).serve_forever()
