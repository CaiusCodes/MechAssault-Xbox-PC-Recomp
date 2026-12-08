// MechAssault PC online game list, a Cloudflare Worker (free plan). It only lists the System Link games people host
// over the internet and hands out join codes: the matches themselves run between the players' PCs, so its traffic is a
// few small requests a minute per host. One Durable Object per game keeps the list in memory; a host that stops
// checking in drops off after kTtlMs, and an object Cloudflare unloads starts empty and refills from the next
// check-ins (a host keeps its code: it sends it back with each check-in).
//
// API, plain text, one "word value [maps]" line each (the game reads it with a few lines of C++):
//   POST /v1/host?game=G&ver=V&addr=IP:PORT[&maps=M][&code=C]
//        list (or refresh) this game; answers "ok <your address>", "code <its join code>" (C again when it is free),
//        then "searcher IP:PORT [maps]" per PC searching (the host's game announces itself by broadcast and does not
//        answer searches, so it is told who searches, and sends to them first so their routers let it in)
//   POST /v1/unhost?game=G&ver=V&addr=IP:PORT  take it off
//   GET  /v1/list?game=G&ver=V[&addr=IP:PORT[&maps=M]]
//        "you <your address>", then "host IP:PORT [maps]" per game; with addr the caller is searching at that address
//        for a while
//   GET  /v1/join?game=G&ver=V&code=C[&addr=IP:PORT[&maps=M]]
//        "you <your address>" and "host IP:PORT [maps]" for the game with that code (404 "no game" without one); with
//        addr the caller is searching, as for list
// addr is where a PC's System Link socket is reached from the internet: its public IPv4 and the port its router maps.
// maps (M) is "local:public,..." for each of its game's UDP ports, the router's mapping as the PC's STUN request from
// that port saw it, so the other PC can send to each port first (hole punching: most home routers then let the
// replies in, with no UPnP or forwarded ports). When a request arrives over IPv4, addr must carry that same address,
// so nobody can list someone else's machine.

const kTtlMs = 20000;        // a host checks in every 5 s
const kSearchTtlMs = 15000;  // a searcher asks for the list every 4 s
const kMaxHosts = 256;
const kAddr = /^(\d{1,3})\.(\d{1,3})\.(\d{1,3})\.(\d{1,3}):(\d{1,5})$/;
const kMaps = /^\d{1,5}:\d{1,5}(,\d{1,5}:\d{1,5}){0,3}$/;
const kCodeLetters = 'ACDEFHJKMNPQRTVWXY3479';  // no 0/O, 1/I/L, 2/Z, 5/S, 6/G, 8/B: easy to read out and type
const kCode = /^[ACDEFHJKMNPQRTVWXY3479]{4}$/;

function text(body, status = 200) {
    return new Response(body, {status, headers: {'content-type': 'text/plain; charset=utf-8', 'cache-control': 'no-store'}});
}

// a public IPv4 address and a port, or null
function parseAddr(s) {
    const m = kAddr.exec(s || '');
    if (!m) return null;
    const b = m.slice(1, 5).map(Number), port = Number(m[5]);
    if (b.some(x => x > 255) || port < 1 || port > 65535) return null;
    const priv = b[0] === 10 || b[0] === 127 || b[0] === 0 || b[0] >= 224 || (b[0] === 172 && (b[1] & 0xf0) === 16) ||
                 (b[0] === 192 && b[1] === 168) || (b[0] === 169 && b[1] === 254) || (b[0] === 100 && (b[1] & 0xc0) === 64);
    if (priv) return null;
    return {ip: b.join('.'), port, key: `${b.join('.')}:${port}`};
}

// "local:public,..." with every port 1-65535, or '' when absent or malformed
function parseMaps(s) {
    if (!kMaps.test(s || '')) return '';
    return s.split(',').every(p => p.split(':').every(n => Number(n) >= 1 && Number(n) <= 65535)) ? s : '';
}

function newCode(taken) {
    for (let tries = 0; tries < 100; tries++) {
        let c = '';
        const r = new Uint8Array(4);
        crypto.getRandomValues(r);
        for (const x of r) c += kCodeLetters[x % kCodeLetters.length];
        if (!taken.has(c)) return c;
    }
    return null;
}

const line = (word, key, maps) => `${word} ${key}${maps ? ' ' + maps : ''}\n`;

export class Lobby {
    constructor(state, env) {
        this.hosts = new Map();      // "ip:port" -> {ver, seen, code, maps}
        this.codes = new Map();      // code -> "ip:port"
        this.searchers = new Map();  // "ip:port" -> {ver, seen, maps}
    }

    drop(key) {
        const h = this.hosts.get(key);
        if (h && this.codes.get(h.code) === key) this.codes.delete(h.code);
        this.hosts.delete(key);
    }

    search(addr, ver, maps, now) {
        if (addr && (this.searchers.has(addr.key) || this.searchers.size < kMaxHosts))
            this.searchers.set(addr.key, {ver, seen: now, maps});
    }

    async fetch(request) {
        const url = new URL(request.url);
        const seen = request.headers.get('x-client-ip') || '';
        const ver = url.searchParams.get('ver') || '';
        const now = Date.now();
        for (const [k, h] of this.hosts) if (now - h.seen > kTtlMs) this.drop(k);
        for (const [k, h] of this.searchers) if (now - h.seen > kSearchTtlMs) this.searchers.delete(k);
        const addr = parseAddr(url.searchParams.get('addr'));
        const maps = parseMaps(url.searchParams.get('maps'));
        if (addr && seen.includes('.') && seen !== addr.ip) return text('addr is not yours\n', 403);
        if (url.pathname === '/v1/list') {
            this.search(addr, ver, maps, now);
            let out = `you ${seen}\n`;
            for (const [k, h] of this.hosts) if (h.ver === ver) out += line('host', k, h.maps);
            return text(out);
        }
        if (url.pathname === '/v1/join') {
            const code = (url.searchParams.get('code') || '').toUpperCase();
            const key = kCode.test(code) ? this.codes.get(code) : undefined;
            const h = key && this.hosts.get(key);
            if (!h || h.ver !== ver) return text('no game\n', 404);
            this.search(addr, ver, maps, now);
            return text(`you ${seen}\n` + line('host', key, h.maps));
        }
        if (!addr) return text('bad addr\n', 400);
        if (url.pathname === '/v1/unhost') {
            this.drop(addr.key);
            return text(`ok ${seen}\n`);
        }
        if (url.pathname === '/v1/host') {
            let h = this.hosts.get(addr.key);
            if (!h) {
                if (this.hosts.size >= kMaxHosts) return text('full\n', 503);
                // the code it had, when it comes back after the object was unloaded and nobody took it meanwhile
                const want = (url.searchParams.get('code') || '').toUpperCase();
                const code = kCode.test(want) && !this.codes.has(want) ? want : newCode(this.codes);
                if (!code) return text('full\n', 503);
                h = {code};
                this.codes.set(code, addr.key);
                this.hosts.set(addr.key, h);
            }
            Object.assign(h, {ver, seen: now, maps});
            let out = `ok ${seen}\ncode ${h.code}\n`;
            for (const [k, s] of this.searchers) if (s.ver === ver && k !== addr.key) out += line('searcher', k, s.maps);
            return text(out);
        }
        return text('not found\n', 404);
    }
}

export default {
    async fetch(request, env) {
        const url = new URL(request.url);
        const game = url.searchParams.get('game') || '';
        if (!/^[a-z0-9]{1,16}$/.test(game)) return text('bad game\n', 400);
        if (!url.searchParams.get('ver')) return text('bad ver\n', 400);
        const get = url.pathname === '/v1/list' || url.pathname === '/v1/join';
        const post = url.pathname === '/v1/host' || url.pathname === '/v1/unhost';
        if (!((get && request.method === 'GET') || (post && request.method === 'POST'))) return text('not found\n', 404);
        const headers = new Headers({'x-client-ip': request.headers.get('cf-connecting-ip') || ''});
        const stub = env.LOBBY.get(env.LOBBY.idFromName(game));
        return stub.fetch(new Request(url.toString(), {method: request.method, headers}));
    },
};
