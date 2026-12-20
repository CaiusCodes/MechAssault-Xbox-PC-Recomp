"""A review pack of every texture on the AI list: the console's image and its AI upscale, made the way the runtime
makes it (ncnn, the PBRify SPAN model in sdk/third_party/pbrify, 4x then halved for 2x, alpha stretched bilinearly,
the grain step of texturedumper.cpp AddGrain). The runtime then block compresses (BC1/BC3); the pack shows the image
before that.

  py -3 ai_review.py <game folder> <out folder> [--only N] [--check <textures/ai/2x folder>]
"""
import argparse
import collections
import html
import json
import os
import re
import sys
import time

import numpy as np
from PIL import Image

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ai_textures_scan as scan  # noqa: E402
import texkey  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
MODEL = os.path.join(HERE, '..', '..', 'sdk', 'third_party', 'pbrify')

# ---- the console's texture as RGBA8 -------------------------------------------------------------------------------


def unswizzle_index(w, h):
    """for each linear texel (y*w+x), its place in Xbox swizzled (Morton) memory"""
    xs, ys = np.meshgrid(np.arange(w), np.arange(h))
    off = np.zeros((h, w), np.int64)
    bit, xb, yb = 0, 1, 1
    while xb < w or yb < h:
        if xb < w:
            off |= ((xs & xb) != 0).astype(np.int64) << bit
            bit += 1
            xb <<= 1
        if yb < h:
            off |= ((ys & yb) != 0).astype(np.int64) << bit
            bit += 1
            yb <<= 1
    return off.ravel()


def rgb565(c):
    r = (c >> 11) & 31
    g = (c >> 5) & 63
    b = c & 31
    return np.stack([(r * 527 + 23) >> 6, (g * 259 + 33) >> 6, (b * 527 + 23) >> 6], -1).astype(np.int32)


def decode_dxt(fmt, w, h, data):
    bw, bh = max(1, (w + 3) // 4), max(1, (h + 3) // 4)
    step = 8 if fmt == 0x0C else 16
    blk = np.frombuffer(data[:bw * bh * step], np.uint8).reshape(bw * bh, step)
    cb = blk[:, step - 8:]
    c0 = cb[:, 0].astype(np.int32) | cb[:, 1].astype(np.int32) << 8
    c1 = cb[:, 2].astype(np.int32) | cb[:, 3].astype(np.int32) << 8
    idx = (cb[:, 4:8].astype(np.uint32) * np.array([1, 1 << 8, 1 << 16, 1 << 24], np.uint32)).sum(1).astype(np.uint32)
    p0, p1 = rgb565(c0), rgb565(c1)
    four = (c0 > c1) | (fmt != 0x0C)
    p2 = np.where(four[:, None], (2 * p0 + p1) // 3, (p0 + p1) // 2)
    p3 = np.where(four[:, None], (p0 + 2 * p1) // 3, 0)
    pal = np.stack([p0, p1, p2, p3], 1)  # n,4,3
    sel = (idx[:, None] >> (2 * np.arange(16, dtype=np.uint32))) & 3  # n,16
    rgb = np.take_along_axis(pal, sel[:, :, None].astype(np.int64).repeat(3, 2), 1)
    a = np.full((len(blk), 16), 255, np.int32)
    if fmt == 0x0C:
        a[(~four[:, None]) & (sel == 3)] = 0
    elif fmt == 0x0E:
        ab = blk[:, :8]
        nib = np.stack([ab & 15, ab >> 4], -1).reshape(len(blk), 16).astype(np.int32)
        a = nib * 17
    else:
        a0, a1 = blk[:, 0].astype(np.int32), blk[:, 1].astype(np.int32)
        bits = np.zeros(len(blk), np.uint64)
        for i in range(6):
            bits |= blk[:, 2 + i].astype(np.uint64) << np.uint64(8 * i)
        ai = ((bits[:, None] >> (np.arange(16, dtype=np.uint64) * np.uint64(3))) & np.uint64(7)).astype(np.int32)
        k = np.arange(8)
        eight = np.where(k[None] == 0, a0[:, None], np.where(k[None] == 1, a1[:, None],
                         ((8 - k[None]) * a0[:, None] + (k[None] - 1) * a1[:, None]) // 7))
        six = np.where(k[None] == 0, a0[:, None], np.where(k[None] == 1, a1[:, None],
                       np.where(k[None] < 6, ((6 - k[None]) * a0[:, None] + (k[None] - 1) * a1[:, None]) // 5,
                                np.where(k[None] == 6, 0, 255))))
        lut = np.where((a0 > a1)[:, None], eight, six)
        a = np.take_along_axis(lut, ai, 1)
    px = np.concatenate([rgb, a[:, :, None]], -1).reshape(bh, bw, 4, 4, 4).transpose(0, 2, 1, 3, 4)
    return px.reshape(bh * 4, bw * 4, 4)[:h, :w].astype(np.uint8)


def decode(fmt, w, h, data):
    if fmt in (0x0C, 0x0E, 0x0F):
        return decode_dxt(fmt, w, h, data)
    n = w * h
    order = unswizzle_index(w, h)
    if fmt in (0x06, 0x07):
        v = np.frombuffer(data[:n * 4], np.uint8).reshape(n, 4)[order]
        px = v[:, [2, 1, 0, 3]].copy()
        if fmt == 0x07:
            px[:, 3] = 255
    else:
        c = np.frombuffer(data[:n * 2], '<u2').astype(np.int32)[order]
        if fmt == 0x05:
            px = np.concatenate([rgb565(c), np.full((n, 1), 255)], 1)
        elif fmt == 0x04:
            px = np.stack([(c >> 8) & 15, (c >> 4) & 15, c & 15, c >> 12], -1) * 17
        else:
            raise ValueError(hex(fmt))
    return px.reshape(h, w, 4).astype(np.uint8)


# ---- the runtime's AI steps ---------------------------------------------------------------------------------------

_net = None


def net():
    global _net
    if _net is None:
        import ncnn
        n = ncnn.Net()
        n.opt.use_vulkan_compute = ncnn.get_gpu_count() > 0
        n.opt.use_fp16_packed = True
        n.opt.use_fp16_storage = True
        n.opt.use_fp16_arithmetic = False
        n.opt.num_threads = max(1, os.cpu_count() // 2)
        n.load_param(os.path.join(MODEL, 'span4x.ncnn.param'))
        n.load_model(os.path.join(MODEL, 'span4x.ncnn.bin'))
        _net = n
    return _net


def upscale4x(px):
    import ncnn
    h, w = px.shape[:2]
    rgb = np.ascontiguousarray(px[:, :, :3].transpose(2, 0, 1).astype(np.float32) / 255)
    ex = net().create_extractor()
    ex.input('in0', ncnn.Mat(rgb))
    _, out = ex.extract('out0')
    o = np.array(out)  # 3,H,W
    up = np.empty((h * 4, w * 4, 4), np.uint8)
    up[:, :, :3] = np.clip(o.transpose(1, 2, 0) * 255 + 0.5, 0, 255).astype(np.uint8)
    a = px[:, :, 3]
    if (a == 255).all():
        up[:, :, 3] = 255
    else:
        def coords(n, sn):
            f = np.clip((np.arange(n) + 0.5) / 4 - 0.5, 0, sn - 1)
            i0 = f.astype(int)
            return i0, np.minimum(i0 + 1, sn - 1), f - i0
        y0, y1, ty = coords(h * 4, h)
        x0, x1, tx = coords(w * 4, w)
        af = a.astype(np.float32)
        top = af[y0][:, x0] * (1 - tx) + af[y0][:, x1] * tx
        bot = af[y1][:, x0] * (1 - tx) + af[y1][:, x1] * tx
        up[:, :, 3] = (top * (1 - ty[:, None]) + bot * ty[:, None] + 0.5).astype(np.uint8)
    return up


def halve(px):
    h, w = px.shape[:2]
    p = px.astype(np.uint32)
    s = p[0:h:2, 0:w:2] + p[0:h:2, 1:w:2] + p[1:h:2, 0:w:2] + p[1:h:2, 1:w:2]
    return ((s + 2) // 4).astype(np.uint8)


def cubic_taps(n, sn):
    i = np.arange(n)
    f = (i + 0.5) * sn / n - 0.5
    b = np.floor(f)
    t = (f - b).astype(np.float32)
    k = np.stack([((-0.5 * t + 1.0) * t - 0.5) * t, (1.5 * t - 2.5) * t * t + 1.0,
                  ((-1.5 * t + 2.0) * t + 0.5) * t, (0.5 * t - 0.5) * t * t], 1)
    idx = np.clip(b[:, None].astype(int) - 1 + np.arange(4)[None], 0, sn - 1)
    return idx, k


def resize_cubic(src, w, h):
    sh, sw = src.shape[:2]
    s = src[:, :, :3].astype(np.float32)
    xi, xw = cubic_taps(w, sw)
    yi, yw = cubic_taps(h, sh)
    row = (s[:, xi] * xw[None, :, :, None]).sum(2)  # sh,w,3
    return (row[yi] * yw[:, :, None, None]).sum(1)  # h,w,3


def add_grain(px, src):
    h, w = px.shape[:2]
    up = resize_cubic(src, w, h)
    sigma = w / src.shape[1]
    r = int(np.ceil(sigma * 3))
    k = np.exp(-0.5 * np.arange(-r, r + 1) ** 2 / sigma ** 2).astype(np.float32)
    k /= k.sum()
    xi = np.clip(np.arange(w)[:, None] + np.arange(-r, r + 1)[None], 0, w - 1)
    tmp = (up[:, xi] * k[None, None, :, None]).sum(2)
    yi = np.clip(np.arange(h)[:, None] + np.arange(-r, r + 1)[None], 0, h - 1)
    blur = (tmp[yi] * k[None, :, None, None]).sum(1)
    g = up - blur
    g *= 0.7 * 24 / (24 + np.abs(g))
    out = px.copy()
    out[:, :, :3] = np.clip(px[:, :, :3] + g + 0.5, 0, 255).astype(np.uint8)
    return out


def make_ai(src, scale):
    px = upscale4x(src)
    if scale == 2:
        px = halve(px)
    return add_grain(px, src)


# ---- which ones to look at first ----------------------------------------------------------------------------------

SUSPECT = [
    ('text', re.compile(r'(^|/)(fonts|menus)/|text|font|letter|label|sign|logo|credits|title|insignia|number|digit|'
                        r'xboxdings|button_|word|name', re.I)),
    ('HUD', re.compile(r'(^|/)sprites/(hud|targeting|controls|mechstat|multi)/|hud|retic|radar|compass|crosshair', re.I)),
    ('HUD halves / masks / bars', re.compile(r'_ss\b|_ss[ _.]|mask|bar[_.]|meter|half|direct', re.I)),
    ('decal', re.compile(r'decal', re.I)),
    ('glow', re.compile(r'glow|flare|lightray|shine', re.I)),
]


def flags(e):
    return [name for name, rx in SUSPECT if rx.search(e['name'])]


def group(e):
    p = e['name'].split('/')
    if p[0].lower() == 'sprites' and len(p) > 2:
        return 'Sprites/' + p[1]
    if p[0].lower() == 'models' and len(p) > 2:
        return 'Models/' + p[1].capitalize()
    return p[0] if len(p) > 1 else '(no folder)'


PAGE = r"""<!doctype html><meta charset="utf-8"><title>MechAssault AI textures: review</title>
<style>
body{font:14px system-ui,sans-serif;margin:0;background:#16181c;color:#e8e8e8}
header{position:sticky;top:0;background:#20232a;padding:10px 16px;border-bottom:1px solid #333;z-index:2;display:flex;gap:14px;align-items:center;flex-wrap:wrap}
h1{font-size:17px;margin:0} h2{font-size:15px;margin:22px 16px 6px;color:#9cc4ff}
button{font:inherit;padding:6px 12px;border-radius:6px;border:1px solid #556;background:#2d3340;color:#fff;cursor:pointer}
button.main{background:#2f6bd8;border-color:#2f6bd8}
.grid{display:flex;flex-wrap:wrap;gap:10px;padding:0 16px}
.t{background:#20232a;border:1px solid #333;border-radius:8px;padding:8px;width:min(100%,560px)}
.t.keep{border-color:#e0a030;background:#2a2418}
.pair{display:flex;gap:6px;align-items:flex-start}
.pair figure{margin:0;flex:1;min-width:0}
.pair img{width:100%;image-rendering:pixelated;background:repeating-conic-gradient(#444 0 25%,#333 0 50%) 0 0/16px 16px;cursor:zoom-in}
.pair img.ai{image-rendering:auto}
figcaption{font-size:11px;color:#999}
.n{font-size:12px;word-break:break-all} .m{font-size:11px;color:#999}
.f{display:inline-block;font-size:11px;background:#5a3a14;color:#ffcf8a;border-radius:4px;padding:1px 5px;margin:2px 3px 0 0}
label{display:flex;gap:6px;align-items:center;margin-top:6px;font-weight:600}
#z{position:fixed;inset:0;background:#000d;display:none;z-index:9;overflow:auto;cursor:zoom-out}
#z div{display:flex;gap:8px;padding:12px;justify-content:center;align-items:flex-start}
#z img{max-width:49vw;image-rendering:pixelated} #z img.ai{image-rendering:auto}
</style>
<header><h1>MechAssault AI textures: review</h1><span id="c"></span>
<button class="main" onclick="save()">Save keep-original.txt</button>
<button onclick="flt(0)">All</button><button onclick="flt(1)">Flagged only</button><button onclick="flt(2)">Ticked only</button>
<span class="m">__SUMMARY__</span></header>
<div id="z" onclick="this.style.display='none'"><div></div></div>
__BODY__
<script>
const S='ma-ai-keep';let keep=new Set(JSON.parse(localStorage.getItem(S)||'[]'));
function upd(){document.querySelectorAll('.t').forEach(t=>{const k=t.dataset.k,c=t.querySelector('input');c.checked=keep.has(k);t.classList.toggle('keep',c.checked)});
document.getElementById('c').textContent=keep.size+' kept original';localStorage.setItem(S,JSON.stringify([...keep]))}
document.addEventListener('change',e=>{if(e.target.type!='checkbox')return;const k=e.target.closest('.t').dataset.k;e.target.checked?keep.add(k):keep.delete(k);upd()});
document.addEventListener('click',e=>{if(e.target.tagName!='IMG'||e.target.closest('#z'))return;const t=e.target.closest('.t'),z=document.getElementById('z');
z.firstElementChild.innerHTML='';t.querySelectorAll('.pair img').forEach(i=>{const c=i.cloneNode();c.style.width=(i.dataset.w*(i.classList.contains('ai')?1:2))+'px';z.firstElementChild.appendChild(c)});z.style.display='block'});
function flt(m){document.querySelectorAll('.t').forEach(t=>t.style.display=(m==0||(m==1&&t.dataset.f)||(m==2&&keep.has(t.dataset.k)))?'':'none')}
function save(){const b=new Blob(['# MechAssault AI textures kept original: one bytes key in hex per line\n'+[...keep].sort().join('\n')+'\n'],{type:'text/plain'});
const a=document.createElement('a');a.href=URL.createObjectURL(b);a.download='keep-original.txt';a.click()}
upd();
</script>
"""


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('folder')
    ap.add_argument('out')
    ap.add_argument('--only', type=int, default=0)
    ap.add_argument('--scale', type=int, default=2)
    ap.add_argument('--check', help="a textures/ai/2x folder the runtime made: compare with this pack's images")
    a = ap.parse_args()

    img = os.path.join(a.out, 'img')
    os.makedirs(img, exist_ok=True)
    entries, seen = [], set()
    for r in scan.records(a.folder):
        fmt = scan.FLAGS_FORMAT.get(r['flags'])
        w, h = r['width'], r['height']
        if fmt is None or w < scan.MIN_SIDE or h < scan.MIN_SIDE or w & (w - 1) or h & (h - 1):
            continue
        k = texkey.bytes_key(fmt, w, h, r['bits'])
        if k in seen:
            for e in entries:
                if e['k'] == k and r['file'] not in e['files']:
                    e['files'].append(r['file'])
                    break
            continue
        seen.add(k)
        entries.append(dict(k=k, key='%016x' % k, fmt=fmt, w=w, h=h, name=r['name'], files=[r['file']],
                            bits=r['bits']))
    print(len(entries), 'textures')
    if a.only:
        entries = entries[:a.only]

    t0 = time.time()
    for i, e in enumerate(entries):
        base = os.path.join(img, e['key'])
        if not os.path.exists(base + '_ai.webp'):
            src = decode(e['fmt'], e['w'], e['h'], e['bits'])
            Image.fromarray(src, 'RGBA').save(base + '.png', optimize=True)
            ai = make_ai(src, a.scale)
            Image.fromarray(ai, 'RGBA').save(base + '_ai.webp', lossless=True, method=4)
        if i % 100 == 0:
            print(f'{i}/{len(entries)} {time.time() - t0:.0f}s', flush=True)
    print(f'made in {time.time() - t0:.0f}s')

    if a.check:
        diffs = []
        for e in entries:
            p = os.path.join(a.check, '%016x.dds' % texkey.ai_key(e['k'], a.scale))
            if os.path.exists(p):
                ref = np.asarray(Image.open(p).convert('RGBA')).astype(np.float32)
                mine = np.asarray(Image.open(os.path.join(img, e['key'] + '_ai.webp')).convert('RGBA')).astype(np.float32)
                if ref.shape == mine.shape:
                    mse = ((ref[:, :, :3] - mine[:, :, :3]) ** 2).mean()
                    diffs.append((10 * np.log10(255 ** 2 / max(mse, 1e-9)), e['name']))
        diffs.sort()
        if diffs:
            print(f'checked against the runtime: {len(diffs)} images, PSNR median {diffs[len(diffs) // 2][0]:.1f} dB, '
                  f'worst {diffs[0][0]:.1f} dB ({diffs[0][1]})')

    groups = collections.defaultdict(list)
    for e in entries:
        e['flags'] = flags(e)
        groups[group(e)].append(e)
    order = sorted(groups, key=lambda g: (-sum(1 for e in groups[g] if e['flags']) / len(groups[g]), g.lower()))
    body = []
    for g in order:
        L = sorted(groups[g], key=lambda e: (not e['flags'], e['name'].lower()))
        nf = sum(1 for e in L if e['flags'])
        body.append(f'<h2>{html.escape(g)} <span class="m">({len(L)} textures, {nf} flagged)</span></h2><div class="grid">')
        for e in L:
            fl = ''.join(f'<span class="f">{html.escape(f)}</span>' for f in e['flags'])
            files = ', '.join(x.replace('.mgf', '') for x in e['files'][:6]) + (
                f' and {len(e["files"]) - 6} more' if len(e['files']) > 6 else '')
            dw = min(270, max(e['w'], 64))
            body.append(
                f'<div class="t" data-k="{e["key"]}" data-f="{"1" if e["flags"] else ""}">'
                f'<div class="pair"><figure><img loading="lazy" src="img/{e["key"]}.png" data-w="{e["w"]}">'
                f'<figcaption>console {e["w"]}x{e["h"]} {texkey.FORMATS[e["fmt"]][0]}</figcaption></figure>'
                f'<figure><img class="ai" loading="lazy" src="img/{e["key"]}_ai.webp" data-w="{e["w"] * a.scale}">'
                f'<figcaption>AI {a.scale}x {e["w"] * a.scale}x{e["h"] * a.scale}</figcaption></figure></div>'
                f'<div class="n">{html.escape(e["name"])}</div><div class="m">{e["key"]} · {html.escape(files)}</div>'
                f'{fl}<label><input type="checkbox"> Keep original</label></div>')
        body.append('</div>')
    nflag = sum(1 for e in entries if e['flags'])
    summary = (f'{len(entries)} textures (every one on the AI list), {nflag} flagged as likely problems '
               f'(sorted first). AI {a.scale}x shown, before block compression. Click a picture to see it larger.')
    page = PAGE.replace('__BODY__', '\n'.join(body)).replace('__SUMMARY__', html.escape(summary))
    open(os.path.join(a.out, 'index.html'), 'w', encoding='utf-8').write(page)
    json.dump([{k: v for k, v in e.items() if k not in ('bits', 'k')} for e in entries],
              open(os.path.join(a.out, 'textures.json'), 'w'), indent=0)
    print('flagged', nflag)


if __name__ == '__main__':
    main()
