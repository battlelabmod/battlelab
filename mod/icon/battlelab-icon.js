// The Battle Lab logo (board launcher-logo; the user's picks over rounds 14-32, locked 2026-11-28; it replaced the violet
// "Mind ripple", which is in git before this file's commit).
// A battered red cog, eight broad teeth, rust under chipped paint, grime caught in its crevices. Its core is a dark pit
// behind a dirty lens with a piece cracked loose, and BL glows white-hot inside. A rusty single-ended spanner lies across
// the base. Both have a side wall, so they read as cut from plate. Original art: nothing traced, no game art.
// For the launcher and the setup only: the game keeps its own icon (board game-icon-original).
//
// BattlelabIcon.svg(px) -> SVG text for that pixel size, BattlelabIcon.SIZES -> the sizes in the .ico.
// window.ONLY_SPANNER = true before loading this file draws the spanner alone (the Patch Notes avatar and the Patreon
// release thumbnail, mod/patreon/thumb.html).
// window.ICON_WORD = { box, cont, fit, px, pxAt } before loading this file draws another word in place of BL: outlines in
// BL's form, their fit, and for the tiny drawing its pixels ([column, row, width, height] from pxAt, 16 units each).
// Four drawings: full (40 px and up: every detail), mid (28-39: no cracks, dust or tool detail, plain grime), small
// (20-27: the mid drawing with no grime) and tiny (below 20: flat shapes and a pixel-grid BL, no lens or side walls).
// scripts/build-icon.py renders it with headless Chrome (SVG filters do the rust, wear, grime and glow) into
// mod/icon/Battlelab.ico and Battlelab-256.png. Nothing is loaded from the network.
const BattlelabIcon = (() => {
  'use strict';
  const rad = d => d * Math.PI / 180, f = v => (+v).toFixed(2);
  const area = P => P.reduce((s, p, i) => { const q = P[(i + 1) % P.length]; return s + p[0] * q[1] - q[0] * p[1]; }, 0) / 2;
  const pos = P => area(P) < 0 ? P.slice().reverse() : P;
  const enorm = (a, b) => { const dx = b[0] - a[0], dy = b[1] - a[1], l = Math.hypot(dx, dy) || 1; return [dy / l, -dx / l]; };
  const offset = (P, d) => P.map((b, i) => {
    const a = P[(i - 1 + P.length) % P.length], c = P[(i + 1) % P.length], n1 = enorm(a, b), n2 = enorm(b, c);
    const k = d / Math.max(.25, 1 + n1[0] * n2[0] + n1[1] * n2[1]);
    return [b[0] + (n1[0] + n2[0]) * k, b[1] + (n1[1] + n2[1]) * k];
  });
  const pol = (cx, cy, r, deg) => [cx + r * Math.sin(rad(deg)), cy - r * Math.cos(rad(deg))];
  const rot = (P, deg, dx = 0, dy = 0) => P.map(([x, y]) => [dx + x * Math.cos(rad(deg)) - y * Math.sin(rad(deg)), dy + x * Math.sin(rad(deg)) + y * Math.cos(rad(deg))]);
  const d2 = P => 'M' + P.map(q => `${f(q[0])} ${f(q[1])}`).join(' L') + ' Z';
  const rect = (x, y, w, h) => [[x, y], [x + w, y], [x + w, y + h], [x, y + h]];
  const KEY = '#170906';
  let sm = false;   // true while drawing the 24 px version (the 32 px drawing with letters on the 24 px grid)
  const defs = (p, k) => `
    <linearGradient id="${p}glass" x1="0" y1="0" x2="1" y2="1"><stop offset="0" stop-color="#ffffff"/><stop offset=".5" stop-color="#d3e3e8"/><stop offset="1" stop-color="#7f98a3"/></linearGradient>
    <linearGradient id="${p}dark" x1="0" y1="0" x2="1" y2="1"><stop offset="0" stop-color="#40302e"/><stop offset=".6" stop-color="#1c1213"/><stop offset="1" stop-color="#0c0707"/></linearGradient>
    <linearGradient id="${p}pale" x1="0" y1="0" x2="1" y2="0"><stop offset="0" stop-color="#f4f9fa"/><stop offset="1" stop-color="#b4c4cb"/></linearGradient>
    <linearGradient id="${p}collar" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="#f6f8fa"/><stop offset=".5" stop-color="#a9b1ba"/><stop offset="1" stop-color="#5d656f"/></linearGradient>
    <linearGradient id="${p}cork" x1="0" y1="0" x2="1" y2="1"><stop offset="0" stop-color="#ecc08a"/><stop offset="1" stop-color="#96622f"/></linearGradient>
    <linearGradient id="${p}red" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="#ff5b3c"/><stop offset=".45" stop-color="#d21f12"/><stop offset="1" stop-color="#8c0e08"/></linearGradient>
    <linearGradient id="${p}gold" x1="0" y1="0" x2="1" y2="1"><stop offset="0" stop-color="#fff3b0"/><stop offset=".5" stop-color="#f0b530"/><stop offset="1" stop-color="#9a5f0c"/></linearGradient>
    <linearGradient id="${p}gloss" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="#fff" stop-opacity=".38"/><stop offset=".5" stop-color="#fff" stop-opacity="0"/></linearGradient>
    <linearGradient id="${p}label" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="#fffaea"/><stop offset="1" stop-color="#ecd6a0"/></linearGradient>
    <radialGradient id="${p}core"><stop offset="0" stop-color="#fffbe0" stop-opacity=".85"/><stop offset=".55" stop-color="#fff3b0" stop-opacity=".35"/><stop offset="1" stop-color="#fff3b0" stop-opacity="0"/></radialGradient>
    <radialGradient id="${p}tile" gradientUnits="userSpaceOnUse" cx="128" cy="150" r="170"><stop offset="0" stop-color="#e8361f"/><stop offset=".6" stop-color="#a5160e"/><stop offset="1" stop-color="#5c0a08"/></radialGradient>
    <radialGradient id="${p}hub" gradientUnits="objectBoundingBox" cx=".42" cy=".36" r=".75"><stop offset="0" stop-color="#fff9b0"/><stop offset=".5" stop-color="#ffc62a"/><stop offset="1" stop-color="#ef7a10"/></radialGradient>
    <radialGradient id="${p}pit" cx=".5" cy=".55" r=".6"><stop offset="0" stop-color="#7a3208"/><stop offset=".7" stop-color="#2a1208"/><stop offset="1" stop-color="#120807"/></radialGradient>
    ${[['steelR', '#ffffff', '#b9c0c8', '#4d545d'], ['steelF', '#ccd3da', '#a6aeb7', '#828b95'], ['gunR', '#b4bbc3', '#5b6169', '#15171a'], ['gunF', '#5d636b', '#444950', '#2b2e33'], ['goldR', '#fff3b0', '#eeb02c', '#8a520a'], ['redF', '#ea3d28', '#c41b11', '#8a0f0a'], ['redR', '#ff9c84', '#b3170e', '#560806']].map(([n, a, b, c]) => `<linearGradient id="${p}${n}" gradientUnits="userSpaceOnUse" x1="50" y1="20" x2="206" y2="236"><stop offset="0" stop-color="${a}"/><stop offset=".5" stop-color="${b}"/><stop offset="1" stop-color="${c}"/></linearGradient>`).join('')}
    <linearGradient id="${p}hot" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="#fffde0"/><stop offset=".5" stop-color="#ffd23a"/><stop offset="1" stop-color="#ff8414"/></linearGradient>
    <linearGradient id="${p}iron" x1="0" y1="0" x2="1" y2="1"><stop offset="0" stop-color="#4a3632"/><stop offset="1" stop-color="#170b0a"/></linearGradient>
    <filter id="${p}wear" x="-5%" y="-5%" width="110%" height="110%" color-interpolation-filters="sRGB"><feTurbulence type="fractalNoise" baseFrequency=".045" numOctaves="4" seed="7" result="n"/><feColorMatrix in="n" type="matrix" values="0 0 0 0 0  0 0 0 0 0  0 0 0 0 0  16 0 0 0 -5.6" result="m"/><feComposite in="SourceGraphic" in2="m" operator="in"/></filter>
    <filter id="${p}wear2" x="-5%" y="-5%" width="110%" height="110%" color-interpolation-filters="sRGB"><feTurbulence type="fractalNoise" baseFrequency=".08" numOctaves="3" seed="13" result="n"/><feColorMatrix in="n" type="matrix" values="0 0 0 0 0  0 0 0 0 0  0 0 0 0 0  16 0 0 0 -4.9" result="m"/><feComposite in="SourceGraphic" in2="m" operator="in"/></filter>
    <filter id="${p}rust" x="-5%" y="-5%" width="110%" height="110%" color-interpolation-filters="sRGB"><feTurbulence type="fractalNoise" baseFrequency=".03 .05" numOctaves="4" seed="3" result="n"/><feColorMatrix in="n" type="matrix" values="0 0 0 0 .60  0 0 0 0 .29  0 0 0 0 .10  0 9 0 0 -4.4" result="m"/><feComposite in="m" in2="SourceAlpha" operator="in"/></filter>
    <filter id="${p}rust2" x="-5%" y="-5%" width="110%" height="110%" color-interpolation-filters="sRGB"><feTurbulence type="fractalNoise" baseFrequency=".022 .04" numOctaves="4" seed="29" result="n"/><feColorMatrix in="n" type="matrix" values="0 0 0 0 .42  0 0 0 0 .19  0 0 0 0 .07  0 9 0 0 -5.1" result="m"/><feComposite in="m" in2="SourceAlpha" operator="in"/></filter>
    <filter id="${p}glow" x="-40%" y="-40%" width="180%" height="180%"><feGaussianBlur stdDeviation="5"/></filter>
    <filter id="${p}blur" x="-30%" y="-30%" width="160%" height="160%"><feGaussianBlur stdDeviation="${k === 'full' ? 6 : 9}"/></filter>`;

  const letters = (p, sp, st = {}) => {
    if (sp.px) {   // 16 px: B is 4x5 pixels, L is 3x5, one pixel apart
      const [x, y, u] = sp.px;
      const R = [rect(x, y, u, 5 * u), rect(x, y, 3 * u, u), rect(x, y + 2 * u, 3 * u, u), rect(x, y + 4 * u, 3 * u, u), rect(x + 3 * u, y + u, u, u), rect(x + 3 * u, y + 3 * u, u, u), rect(x + 5 * u, y, u, 5 * u), rect(x + 5 * u, y + 4 * u, 3 * u, u)];
      const soft = [rect(x + 3 * u, y, u, u), rect(x + 3 * u, y + 2 * u, u, u), rect(x + 3 * u, y + 4 * u, u, u)];
      return `<path d="${R.map(d2).join(' ')}" fill="${st.fill || '#4a0803'}"/><path d="${soft.map(d2).join(' ')}" fill="${st.fill || '#4a0803'}" opacity=".38"/>`;
    }
    const B = Bpath(sp.B), L = Lpath(sp.L), d = B.all + ' ' + L;
    if (st.mode !== 'rim') return `<path d="${d}" fill-rule="evenodd" fill="${st.fill || '#6a0c06'}"/>`;
    const gw = st.gw ?? 3, kw = st.kw ?? 3;
    return `<path d="${B.outer} ${L}" fill="${KEY}" stroke="${KEY}" stroke-width="${2 * (gw + kw)}" stroke-linejoin="round"/>
      <path d="${d}" fill="none" stroke="url(#${p}gold)" stroke-width="${2 * gw}" stroke-linejoin="miter"/>
      <path d="${d}" fill-rule="evenodd" fill="url(#${p}red)"/><path d="${d}" fill-rule="evenodd" fill="url(#${p}gloss)"/>`;
  };

  const MAT = {
    steel: { rim: 'steelR', face: 'steelF', bw: { full: 4, mid: 6, tiny: 0 } },
    gun: { rim: 'gunR', face: 'gunF', bw: { full: 4, mid: 6, tiny: 0 } },
    red: { rim: 'goldR', face: 'redF', bw: { full: 4.5, mid: 7, tiny: 0 } },
  };
  const solid = (parts, m, k, p, o = {}) => {
    const full = k === 'full', kw = o.kw ?? (full ? 6 : k === 'mid' ? 12 : 14), bw = m.bw[k];
    let s = o.shadow === false ? '' : `<g transform="translate(${full ? 4 : 0} ${full ? 8 : 5})" opacity="${full ? .5 : .4}" filter="url(#${p}blur)">${parts.map(P => `<path d="${d2(P)}"/>`).join('')}</g>`;
    s += parts.map(P => `<path d="${d2(P)}" fill="${KEY}" stroke="${KEY}" stroke-width="${kw}" stroke-linejoin="round"/>`).join('');
    s += parts.map(P => `<path d="${d2(P)}" fill="url(#${p}${bw ? m.rim : m.face})"/>`).join('');
    if (bw && o.wear) s += parts.map(P => `<path d="${d2(offset(P, -bw))}" fill="#4b5058"/>`).join('');
    if (bw) s += parts.map(P => `<path d="${d2(offset(P, -bw))}" fill="url(#${p}${m.face})"${o.wear ? ` filter="url(#${p}${o.wear})"` : ''}/>`).join('');
    return s;
  };
  const U24 = 256 / 24;
  const pxLetters = (x, y, u, fill) => letters('', { px: [x, y, u] }, { fill });

  // the heavy cog -----------------------------------------------------------------------------------------------------
  const warCogPts = (cx, cy, Ro, Rr, sd, jit) => {
    const rnd = () => (sd = (sd * 16807) % 2147483647) / 2147483647, N = 8, s = 360 / N, P = [];
    for (let i = 0; i < N; i++) {
      const a = i * s + (rnd() - .5) * 3 * jit, ro = Ro * (1 + (rnd() - .5) * .05 * jit), tt = .5 + (rnd() - .5) * .08 * jit, mid = ro - (ro - Rr) * .32;
      P.push(pol(cx, cy, Rr, a - s * .33), pol(cx, cy, mid, a - s * (tt / 2 + .025)), pol(cx, cy, ro, a - s * (tt / 2 - .07)), pol(cx, cy, ro, a + s * (tt / 2 - .07)), pol(cx, cy, mid, a + s * (tt / 2 + .025)), pol(cx, cy, Rr, a + s * .33), pol(cx, cy, Rr, a + s / 2));
    }
    return pos(P);
  };
  const chunkyCog = (k, p, c, o = {}) => {
    const full = k === 'full', mid = k === 'mid', P = warCogPts(c.cx, c.cy, c.Ro, c.Rr, 5, full ? 1 : 0), bw = full ? 5 : mid ? 7 : 0, dep = full ? 9 : mid ? 8 : 0;
    const face = d2(bw ? offset(P, -bw) : P);
    let s = '';
    if (dep) {   // the thickness of the wheel: a dark side wall below the face
      s += `<g transform="translate(0 ${dep})">${o.shadow === false ? '' : `<path d="${d2(P)}" transform="translate(${full ? 4 : 0} ${full ? 7 : 4})" fill="#000" opacity=".5" filter="url(#${p}blur)"/>`}<path d="${d2(P)}" fill="${KEY}" stroke="${KEY}" stroke-width="${full ? 6 : 12}" stroke-linejoin="round"/><path d="${d2(P)}" fill="#2c2623"/>${full ? `<path d="${d2(P)}" filter="url(#${p}rust)" opacity=".55"/>` : ''}</g>`;
    }
    s += solid([P], MAT.gun, k, p, { ...o, shadow: dep ? false : o.shadow });
    if (full) s += `<path d="${face}" filter="url(#${p}rust)"/>`;
    s += `<path d="${face}" fill="url(#${p}redF)"${full ? ` filter="url(#${p}wear)"` : ''}/>`;
    if (full) s += `<path d="${face}" filter="url(#${p}rust2)" opacity=".75"/>`;
    const lip = c.hub + (full ? 8 : mid ? 10 : 8);
    if (full) {
      const mr = (c.Rr + lip) / 2;
      s += `<circle cx="${c.cx}" cy="${c.cy}" r="${c.Rr - 6}" fill="none" stroke="#000" stroke-opacity=".32" stroke-width="2.2"/><circle cx="${c.cx}" cy="${c.cy}" r="${c.Rr - 8}" fill="none" stroke="#ffb49c" stroke-opacity=".18" stroke-width="1.2"/>`;
      s += [[20, 6, 30], [112, 9, 22], [203, -7, 28], [291, 8, 18], [158, 5, 14], [250, -6, 20]].map(([a, da, len]) => { const A = pol(c.cx, c.cy, mr + 8, a), B = pol(c.cx, c.cy, mr + 8 - len * .5, a + da * 2); return `<path d="M${f(A[0])} ${f(A[1])} L${f(B[0])} ${f(B[1])}" stroke="#ffc0a8" stroke-opacity=".4" stroke-width="1.2"/>`; }).join('');
      for (let i = 0; i < 8; i++) { const B = pol(c.cx, c.cy, mr, 22.5 + i * 45); s += `<circle cx="${f(B[0] + 1)}" cy="${f(B[1] + 1.6)}" r="4.6" fill="#000" opacity=".5"/><circle cx="${f(B[0])}" cy="${f(B[1])}" r="3.9" fill="url(#${p}gunR)"/><circle cx="${f(B[0])}" cy="${f(B[1])}" r="1.5" fill="#000" opacity=".35"/>`; }
    }
    s += `<circle cx="${c.cx}" cy="${c.cy}" r="${lip}" fill="${KEY}" stroke="${KEY}" stroke-width="${full ? 3 : 5}"/>` + (k !== 'tiny' ? `<circle cx="${c.cx}" cy="${c.cy}" r="${lip}" fill="url(#${p}gunR)"/>` : '');
    if (full) s += `<circle cx="${c.cx}" cy="${c.cy}" r="${lip}" filter="url(#${p}rust2)" opacity=".8"/>`;
    s += `<circle cx="${c.cx}" cy="${c.cy}" r="${c.hub}" fill="url(#${p}pit)" stroke="#000" stroke-opacity=".6" stroke-width="${full ? 2 : 3}"/>`;
    if (full) s += `<path d="M${f(c.cx - c.hub * .86)} ${f(c.cy - c.hub * .5)} A${c.hub} ${c.hub} 0 0 1 ${f(c.cx + c.hub * .86)} ${f(c.cy - c.hub * .5)} A${c.hub * 1.25} ${c.hub * 1.25} 0 0 0 ${f(c.cx - c.hub * .86)} ${f(c.cy - c.hub * .5)} Z" fill="#000" opacity=".5"/><circle cx="${c.cx}" cy="${c.cy + 4}" r="${c.hub * .8}" fill="#ff5a00" opacity=".16" filter="url(#${p}glow)"/>`;
    return s;
  };
  const G = {
    // the spanner laid across the bottom, in front
    base: k => k === 'full' ? { c: { cx: 128, cy: 110, Ro: 108, Rr: 85, hub: 53 }, b: { x: 93, y: 82, w: 35, h: 56, t: 12.5 }, l: { x: 136, y: 82, w: 28, h: 56, t: 12.5 }, wr: [{ at: [208, 196], dir: -9, r: 36, j: 15, hw: 13, len: 164, tilt: 6, grip: [70, 120] }] }
      : sm ? { c: { cx: 128, cy: 10.5 * U24, Ro: 106, Rr: 85, hub: 62 }, b: { x: 7 * U24, y: 6.5 * U24, w: 5 * U24, h: 8 * U24, t: 2 * U24 }, l: { x: 13 * U24, y: 6.5 * U24, w: 4 * U24, h: 8 * U24, t: 2 * U24 }, wr: [{ at: [212, 204], dir: -6, r: 38, j: 16, hw: 15, len: 160, tilt: 4, grip: [70, 116] }] }
      : k === 'mid' ? { c: { cx: 128, cy: 112, Ro: 106, Rr: 85, hub: 60 }, b: { x: 88, y: 80, w: 40, h: 64, t: 16 }, l: { x: 136, y: 80, w: 32, h: 64, t: 16 }, wr: [{ at: [212, 204], dir: -6, r: 38, j: 16, hw: 15, len: 160, tilt: 4, grip: [70, 116] }] }
      : { c: { cx: 128, cy: 120, Ro: 116, Rr: 93, hub: 76 }, px: [64, 80, 16], wr: [{ at: [214, 222], dir: 0, r: 32, j: 13, hw: 15, len: 170, tilt: 0 }] },
  };
  const hotDef = (p, y0, y1) => `<defs><linearGradient id="${p}hu" gradientUnits="userSpaceOnUse" x1="0" y1="${f(y0)}" x2="0" y2="${f(y1)}"><stop offset="0" stop-color="#fffde0"/><stop offset=".5" stop-color="#ffd23a"/><stop offset="1" stop-color="#ff8414"/></linearGradient></defs>`;
  const TUNE = { rs: .88, cut: .24, tall: 1.2 };
  // the pair kept straight: stretched a little taller if wide, outer corners cut at 45 degrees, as big as the circle allows
  let INK = null;   // the letters last drawn, so the lens can put its grime over them
  const fitStraight = (k, p, c, F, o = {}) => {
    const full = k === 'full', R = c.hub * (full ? TUNE.rs : TUNE.rs + .04), cx = c.cx, cy = c.cy, q = o.cut ?? F.cut ?? TUNE.cut, tall = o.tall ?? TUNE.tall;
    const { x0, x1, y0, y1 } = F.box, w = x1 - x0, h = y1 - y0, rho = (w / h) / Math.min(tall, Math.max(1, (w / h) / 1.05));
    const b = R / Math.max(Math.hypot(rho - q, 1), Math.hypot(rho, 1 - q)), a = rho * b, s = a + b - q * b, A = a + 1.5, B = b + 1.5;
    const d = F.cont.map(C => 'M' + C.map(([x, y]) => f(cx + ((x - x0) / w * 2 - 1) * a) + ' ' + f(cy + (1 - (y - y0) / h * 2) * b)).join('L') + 'Z').join('');
    const oct = [[s - B, -B], [A, A - s], [A, s - A], [s - B, B], [B - s, B], [-A, s - A], [-A, A - s], [B - s, -B]].map(([x, y]) => f(cx + x) + ',' + f(cy + y)).join(' ');
    const cl = `clip-path="url(#${p}oct)"`; INK = { d, oct: p + 'oct' };
    return hotDef(p, cy - b, cy + b) + `<defs><clipPath id="${p}oct"><polygon points="${oct}"/></clipPath></defs>`
      + (full ? `<g filter="url(#${p}glow)" opacity=".9"><path d="${d}" fill="#ff5a00" stroke="#ff5a00" stroke-width="5" stroke-linejoin="round" ${cl}/></g>` : '') + `<path d="${d}" fill="url(#${p}hu)" ${cl}/>`;
  };
  const headPts = (r, j) => { const a = r, u0 = -r * .12; return [[a, -j], [u0 + j * .5, -j], [u0, -j * .42], [u0, j * .42], [u0 + j * .5, j], [a, j], [a + r * .06, r * .62], [a - r * .34, r * 1.02], [-r * .55, r * 1.02], [-r * 1.02, r * .5], [-r * 1.02, -r * .5], [-r * .55, -r * 1.02], [a - r * .34, -r * 1.02], [a + r * .06, -r * .62]]; };
  const steelParts = (k, p, parts, o, m = MAT.steel) => {
    const full = k === 'full', bw = m.bw[k]; let s = solid(parts, m, k, p, { ...o, wear: full ? 'wear2' : null });
    if (full) s += parts.map(P => `<path d="${d2(offset(P, -bw))}" filter="url(#${p}rust2)" opacity=".85"/>`).join('');
    return s;
  };
  const groove = (k, G) => k === 'full' ? `<path d="${d2(G)}" fill="#14161a" opacity=".6"/><path d="${d2(G)}" fill="none" stroke="#fff" stroke-opacity=".2" stroke-width="1"/>` : '';
  // a dirty lens over the core, kept barely visible: edge tint, a soft glint, dust and smudges near the rim, a few scratches
  const lens = (k, p, c, lv) => {
    if (!lv || k === 'tiny') return '';
    const { cx, cy, hub: h } = c, o = v => f(Math.min(1, v * lv));
    const arc = (r, a0, a1) => { const A = pol(cx, cy, r, a0), B = pol(cx, cy, r, a1); return `M${f(A[0])} ${f(A[1])} A${f(r)} ${f(r)} 0 0 1 ${f(B[0])} ${f(B[1])}`; };
    if (k !== 'full') return `<path d="${arc(h * .78, -64, -16)}" fill="none" stroke="#fff" stroke-width="${f(h * .14)}" stroke-linecap="round" opacity="${o(.16)}"/>`;
    const ln = (a, r0, r1, da) => { const A = pol(cx, cy, h * r0, a), B = pol(cx, cy, h * r1, a + da); return `M${f(A[0])} ${f(A[1])} L${f(B[0])} ${f(B[1])}`; };
    const scr = `${ln(-40, .2, .62, 14)} ${ln(75, .5, .86, -9)} ${ln(200, .3, .7, 12)} ${ln(250, .55, .9, 5)} ${ln(140, .1, .42, -30)}`;
    const band = rot([[-h * 1.2, -h * .5], [h * 1.2, -h * .5], [h * 1.2, -h * .16], [-h * 1.2, -h * .16]], -38, cx, cy);
    return `<defs><clipPath id="${p}lc"><circle cx="${cx}" cy="${cy}" r="${f(h - .5)}"/></clipPath>
      <radialGradient id="${p}lg" gradientUnits="userSpaceOnUse" cx="${cx}" cy="${cy}" r="${h}"><stop offset=".5" stop-color="#cfe6ff" stop-opacity="0"/><stop offset=".88" stop-color="#cfe6ff" stop-opacity="${o(.06)}"/><stop offset="1" stop-color="#eef6ff" stop-opacity="${o(.17)}"/></radialGradient>
      <radialGradient id="${p}ld" gradientUnits="userSpaceOnUse" cx="${cx}" cy="${cy}" r="${h}"><stop offset=".25" stop-opacity=".3"/><stop offset="1" stop-opacity="1"/></radialGradient>
      <linearGradient id="${p}ls" x1="0" y1="0" x2="1" y2="1"><stop offset="0" stop-color="#fff" stop-opacity="${o(.42)}"/><stop offset=".55" stop-color="#fff" stop-opacity="0"/></linearGradient>
      <filter id="${p}dust" x="0" y="0" width="100%" height="100%" color-interpolation-filters="sRGB"><feTurbulence type="fractalNoise" baseFrequency=".3" numOctaves="2" seed="8" result="n"/><feColorMatrix in="n" type="matrix" values="0 0 0 0 .90  0 0 0 0 .86  0 0 0 0 .76  12 0 0 0 -8.1" result="m"/><feComposite in="m" in2="SourceAlpha" operator="in"/></filter>
      <filter id="${p}smud" x="0" y="0" width="100%" height="100%" color-interpolation-filters="sRGB"><feTurbulence type="fractalNoise" baseFrequency=".028 .05" numOctaves="3" seed="17" result="n"/><feColorMatrix in="n" type="matrix" values="0 0 0 0 .80  0 0 0 0 .76  0 0 0 0 .68  4.5 0 0 0 -2.05" result="m"/><feComposite in="m" in2="SourceAlpha" operator="in"/></filter>
      <radialGradient id="${p}lv" gradientUnits="userSpaceOnUse" cx="${cx}" cy="${cy}" r="${h}"><stop offset=".62" stop-opacity="0"/><stop offset=".9" stop-opacity=".2"/><stop offset="1" stop-opacity=".46"/></radialGradient>
      <filter id="${p}dustD" x="0" y="0" width="100%" height="100%" color-interpolation-filters="sRGB"><feTurbulence type="fractalNoise" baseFrequency=".3" numOctaves="2" seed="8" result="n"/><feColorMatrix in="n" type="matrix" values="0 0 0 0 .36  0 0 0 0 .15  0 0 0 0 .03  12 0 0 0 -7.7" result="m"/><feComposite in="m" in2="SourceAlpha" operator="in"/></filter>
      <filter id="${p}smudD" x="0" y="0" width="100%" height="100%" color-interpolation-filters="sRGB"><feTurbulence type="fractalNoise" baseFrequency=".028 .05" numOctaves="3" seed="17" result="n"/><feColorMatrix in="n" type="matrix" values="0 0 0 0 .40  0 0 0 0 .17  0 0 0 0 .04  4.5 0 0 0 -2.05" result="m"/><feComposite in="m" in2="SourceAlpha" operator="in"/></filter>
      ${INK ? `<clipPath id="${p}li" clip-path="url(#${INK.oct})"><path d="${INK.d}"/></clipPath>` : ''}
      <filter id="${p}lb" x="-20%" y="-20%" width="140%" height="140%"><feGaussianBlur stdDeviation="1.6"/></filter></defs>
      <g clip-path="url(#${p}lc)">
        <circle cx="${cx}" cy="${cy}" r="${h}" fill="url(#${p}lv)"/>
        <path d="M${f(cx - h * .86)} ${f(cy - h * .5)} A${h} ${h} 0 0 1 ${f(cx + h * .86)} ${f(cy - h * .5)} A${h * 1.25} ${h * 1.25} 0 0 0 ${f(cx - h * .86)} ${f(cy - h * .5)} Z" opacity=".26"/>
        <circle cx="${cx}" cy="${cy}" r="${h}" fill="url(#${p}lg)"/>
        ${INK ? `<g clip-path="url(#${p}li)"><circle cx="${cx}" cy="${cy}" r="${h}" fill="url(#${p}ld)" filter="url(#${p}smudD)" opacity="${o(.11)}"/><circle cx="${cx}" cy="${cy}" r="${h}" fill="url(#${p}ld)" filter="url(#${p}dustD)" opacity="${o(.2)}"/><path d="${scr}" fill="none" stroke="#8a3c06" stroke-width=".8" stroke-linecap="round" opacity="${o(.24)}"/></g>` : ''}
        <circle cx="${cx}" cy="${cy}" r="${h}" fill="url(#${p}ld)" filter="url(#${p}smud)" opacity="${o(.075)}"/>
        <circle cx="${cx}" cy="${cy}" r="${h}" fill="url(#${p}ld)" filter="url(#${p}dust)" opacity="${o(.16)}"/>
        <path d="${d2(band)}" fill="#dcebff" opacity="${o(.06)}"/>
        <path d="${arc(h * .82, -70, -14)}" fill="none" stroke="#e6f1ff" stroke-width="${f(h * .12)}" stroke-linecap="round" opacity="${o(.16)}" filter="url(#${p}lb)"/>
        <path d="${arc(h * .9, 116, 154)}" fill="none" stroke="#fff" stroke-width="${f(h * .045)}" stroke-linecap="round" opacity="${o(.09)}" filter="url(#${p}lb)"/>
        <path d="${scr}" fill="none" stroke="#fff" stroke-width=".7" stroke-linecap="round" opacity="${o(.11)}"/>
      </g>
      <circle cx="${cx}" cy="${cy}" r="${f(h - 1.4)}" fill="none" stroke="url(#${p}ls)" stroke-width="1.8"/>`;
  };
  const rng = seed => () => { seed |= 0; seed = seed + 0x6D2B79F5 | 0; let t = Math.imul(seed ^ seed >>> 15, 1 | seed); t = t + Math.imul(t ^ t >>> 7, 61 | t) ^ t; return ((t ^ t >>> 14) >>> 0) / 4294967296; };
  const walk = (R, x, y, th, L, w0, o = {}) => {
    const step = 1.5, n = Math.max(4, Math.round(L / step)), pts = [[x, y, w0]]; let curv = (R() - .5) * .04;
    for (let i = 1; i <= n; i++) {
      curv += (R() - .5) * .035; curv *= .9; th += curv + (o.bend || 0);
      if (R() < .06) th += (R() - .5) * .55;
      x += Math.cos(th) * step; y += Math.sin(th) * step;
      pts.push([x, y, Math.max(.28, w0 * Math.pow(1 - i / n, .75))]);
    }
    return pts;
  };
  const grow = (R, x, y, th, L, w0, depth, o = {}) => {
    const main = walk(R, x, y, th, L, w0, o), out = [main];
    const nb = depth > 0 ? (o.branches ?? (1 + (R() < .45 ? 1 : 0))) : 0;
    for (let b = 0; b < nb; b++) {
      const i = Math.floor(main.length * (.22 + R() * .45)), a = main[i], q = main[i + 1], dir = Math.atan2(q[1] - a[1], q[0] - a[0]) + (R() < .5 ? -1 : 1) * (.28 + R() * .34);
      out.push(...grow(R, a[0], a[1], dir, L * (1 - i / main.length) * (.45 + R() * .4), a[2] * .8, depth - 1, { branches: R() < .35 ? 1 : 0 }));
    }
    return out;
  };
  const fromRim = (R, c, a0, off, L, w0, depth, o) => { const s = pol(c.cx, c.cy, c.hub, a0); return grow(R, s[0], s[1], Math.atan2(c.cy - s[1], c.cx - s[0]) + off, L * c.hub, w0, depth, o); };
  const GLASS = {
    // a piece broken loose at the rim: one crack arcs from rim to rim, the shard it cuts off sits a touch brighter, two cracks run on inward
    shard: (c) => {
      const R = rng(19), h = c.hub, arc = [], n = 34;
      for (let i = 0; i <= n; i++) { const t = i / n, q = pol(c.cx, c.cy, h * (1.02 - .33 * Math.pow(Math.sin(Math.PI * t), .75)) + (R() - .5) * 1.1, 26 + 62 * t); arc.push([q[0], q[1], .5 + 1.0 * Math.sin(Math.PI * t)]); }
      const lines = [arc], m1 = arc[Math.round(n * .42)], m2 = arc[Math.round(n * .7)];
      lines.push(...grow(R, m1[0], m1[1], Math.atan2(c.cy - m1[1], c.cx - m1[0]) + .25, h * .5, 1.2, 1, { branches: 1 }));
      lines.push(...grow(R, m2[0], m2[1], Math.atan2(c.cy - m2[1], c.cx - m2[0]) - .5, h * .3, .9, 0));
      lines.push(...fromRim(R, c, 232, -.5, .34, 1, 1, { bend: .012 }));
      const rimBack = []; for (let i = 0; i <= 10; i++) rimBack.push(pol(c.cx, c.cy, h * 1.03, 88 - 62 * i / 10));
      return { lines, shard: arc.map(q => [q[0], q[1]]).concat(rimBack) };
    },
  };
  const glass = (k, p, c, name) => {
    if (!GLASS[name] || k !== 'full') return '';
    const S = GLASS[name](c), ctr = L => 'M' + L.map(q => f(q[0]) + ' ' + f(q[1])).join(' L');
    const poly = L => { const a = [], b = []; L.forEach((q, i) => { const m = L[Math.max(0, i - 1)], n = L[Math.min(L.length - 1, i + 1)], dx = n[0] - m[0], dy = n[1] - m[1], l = Math.hypot(dx, dy) || 1, w = q[2] / 2; a.push([q[0] - dy / l * w, q[1] + dx / l * w]); b.push([q[0] + dy / l * w, q[1] - dx / l * w]); }); return 'M' + a.concat(b.reverse()).map(q => f(q[0]) + ' ' + f(q[1])).join(' L') + ' Z'; };
    const all = S.lines.concat(S.hair || []), C = all.map(ctr).join(' ');
    let s = `<defs><clipPath id="${p}kc"><circle cx="${c.cx}" cy="${c.cy}" r="${f(c.hub - .5)}"/></clipPath><filter id="${p}kb" x="-20%" y="-20%" width="140%" height="140%"><feGaussianBlur stdDeviation=".8"/></filter></defs><g clip-path="url(#${p}kc)">`;
    if (S.shard) s += `<path d="${d2(S.shard)}" fill="#eaf3ff" opacity=".075"/>`;
    s += `<path d="${C}" fill="none" stroke="#fff" stroke-opacity=".2" stroke-width="2.4" stroke-linecap="round" stroke-linejoin="round" transform="translate(.9 .7)" filter="url(#${p}kb)"/>`;
    s += `<path d="${all.map(poly).join(' ')}" fill="#0a0604" fill-opacity=".66"/>`;
    s += `<path d="${C}" fill="none" stroke="#fff" stroke-opacity=".75" stroke-width=".5" stroke-linecap="round" stroke-dasharray="5 4 9 11 3 7 12 9" transform="translate(.5 .42)"/>`;
    if (S.pit) { const R = rng(3), P = Array.from({ length: 9 }, (_, i) => pol(S.pit[0], S.pit[1], 1.3 + R() * 1.5, i * 40 + R() * 20)); s += `<path d="${d2(P)}" fill="#fff" opacity=".2" filter="url(#${p}kb)" transform="translate(${f(S.pit[0])} ${f(S.pit[1])}) scale(2.2) translate(${f(-S.pit[0])} ${f(-S.pit[1])})"/><path d="${d2(P)}" fill="#fff" opacity=".7"/><circle cx="${f(S.pit[0] + .3)}" cy="${f(S.pit[1] + .3)}" r=".8" fill="#0a0604" opacity=".7"/>`; }
    return s + '</g>';
  };
  const grime = (k, p, c, name) => {
    if (!name || k === 'tiny' || sm) return '';
    const full = k === 'full', { cx, cy, hub: h, Ro, Rr } = c, P = warCogPts(cx, cy, Ro, Rr, 5, full ? 1 : 0), lip = h + (full ? 8 : 10), mr = (Rr + lip) / 2;
    const hole = `M${f(cx - h)} ${f(cy)} a${h} ${h} 0 1 0 ${2 * h} 0 a${h} ${h} 0 1 0 ${-2 * h} 0 Z`, clip = `<clipPath id="${p}gc"><path d="${d2(P)} ${hole}" clip-rule="evenodd"/></clipPath>`;
    const arcP = (r, a0, a1) => { const A = pol(cx, cy, r, a0), B = pol(cx, cy, r, a1); return `M${f(A[0])} ${f(A[1])} A${f(r)} ${f(r)} 0 ${a1 - a0 > 180 ? 1 : 0} 1 ${f(B[0])} ${f(B[1])}`; };
    const st = (d, w, op = 1) => `<path d="${d}" fill="none" stroke="#000" stroke-width="${w}" stroke-opacity="${op}" stroke-linecap="round" stroke-linejoin="round"/>`;
    // the crevice round the steel ring, heavier on its underside; the roots between the teeth
    let sh = `<circle cx="${cx}" cy="${cy}" r="${f(lip + 1.8)}" fill="none" stroke="#000" stroke-width="5" stroke-opacity=".9"/>` + st(arcP(lip + 5, 112, 248), 6.5);
    for (let i = 0; i < 8; i++) { const a = i * 45; sh += st(arcP(Rr - 7.5, a + 13.5, a + 31.5), 5.4, .9); for (const b of [14, 31]) { const q = pol(cx, cy, Rr - 5.5, a + b); sh += `<circle cx="${f(q[0])}" cy="${f(q[1])}" r="4.4"/>`; } }
    if (!full) return `<defs>${clip}</defs><g clip-path="url(#${p}gc)" opacity=".34">${sh}</g>`;
    // the scribed line, the inside of the raised rim, a ring round each bolt
    sh += `<circle cx="${cx}" cy="${cy}" r="${f(Rr - 6)}" fill="none" stroke="#000" stroke-width="1.8" stroke-opacity=".5"/>` + st(d2(offset(P, -8)), 3.2, .55);
    const bolts = Array.from({ length: 8 }, (_, i) => pol(cx, cy, mr, 22.5 + i * 45));
    sh += bolts.map(B => `<circle cx="${f(B[0])}" cy="${f(B[1] + .8)}" r="6" fill="none" stroke="#000" stroke-width="4"/>`).join('');
    if (name !== 'crev') {   // runs: grime carried down by rain and oil, hanging below each bolt and below the ring
      sh += bolts.map((B, i) => { const L = 8 + (i * 5 % 7); return `<ellipse cx="${f(B[0] + (i % 3 - 1) * .8)}" cy="${f(B[1] + 7 + L)}" rx="2.5" ry="${L}"/>`; }).join('');
      sh += [[148, 9], [170, 14], [189, 11], [212, 13]].map(([a, L]) => { const q = pol(cx, cy, lip + 9, a); return `<ellipse cx="${f(q[0])}" cy="${f(q[1] + L)}" rx="2.7" ry="${L}"/>`; }).join('');
      for (const a of [-45, 0, 45, 90, 270]) { const q = pol(cx, cy, Rr - 9, a + 22.5); sh += `<ellipse cx="${f(q[0])}" cy="${f(q[1] + 9)}" rx="2.3" ry="9" fill-opacity=".85"/>`; }
    }
    if (name === 'film') sh += [[18, .88, 13], [96, .86, 11], [150, .9, 12], [218, .86, 14], [272, .9, 11], [334, .84, 12], [62, .68, 9], [300, .68, 9]].map(([a, rr, sz]) => { const q = pol(cx, cy, Ro * rr, a); return `<ellipse cx="${f(q[0])}" cy="${f(q[1])}" rx="${sz}" ry="${f(sz * .8)}" fill-opacity=".6" transform="rotate(${a} ${f(q[0])} ${f(q[1])})"/>`; }).join('');
    const flt = (id, blur, bf, oct, seed, rgb, gain, cut) => `<filter id="${p}${id}" x="-15%" y="-15%" width="130%" height="130%" color-interpolation-filters="sRGB"><feGaussianBlur in="SourceAlpha" stdDeviation="${blur}" result="m"/><feTurbulence type="fractalNoise" baseFrequency="${bf}" numOctaves="${oct}" seed="${seed}" result="n"/><feColorMatrix in="n" type="matrix" values="0 0 0 0 ${rgb[0]}  0 0 0 0 ${rgb[1]}  0 0 0 0 ${rgb[2]}  ${gain} 0 0 0 ${cut}" result="t"/><feComposite in="t" in2="m" operator="in"/></filter>`;
    // edges rubbed back to bare metal, in broken runs
    const worn = `<path d="${d2(offset(P, -6.2))}" fill="none" stroke="#000" stroke-width="1.7" stroke-linejoin="round"/>`;
    return `<defs>${clip}${flt('g1', 3.4, '.025 .035', 4, 23, [.22, .1, .04], 4.5, -1.4)}${flt('g2', 1.5, '.04 .05', 4, 11, [.035, .028, .024], 6, -1.9)}${flt('g3', 2.4, '.33', 2, 5, [.03, .025, .02], 9, -4.6)}${flt('g4', .3, '.07 .09', 3, 41, [.83, .85, .88], 9, -4.3)}</defs>`
      + `<g clip-path="url(#${p}gc)"><g filter="url(#${p}g1)" opacity=".45">${sh}</g><g filter="url(#${p}g2)" opacity=".85">${sh}</g><g filter="url(#${p}g3)" opacity=".4">${sh}</g><g filter="url(#${p}g4)" opacity=".6">${worn}</g></g>`;
  };
  let HOLE = null;   // the ring's opening as last drawn, so the whole drawing can be cut through there
  // cut the opening through everything drawn so far, then outline it
  const pierce = (p, body) => {
    if (!HOLE) return body;
    const H = HOLE, cut = H.dep ? `<clipPath id="${p}hk"><path d="${H.d}"/></clipPath><mask id="${p}hm" maskUnits="userSpaceOnUse" x="0" y="0" width="256" height="256"><rect width="256" height="256" fill="#fff"/><g clip-path="url(#${p}hk)"><path d="${H.d}" transform="translate(0 ${H.dep})"/></g></mask>`
      : `<mask id="${p}hm" maskUnits="userSpaceOnUse" x="0" y="0" width="256" height="256"><rect width="256" height="256" fill="#fff"/><path d="${H.d}"/></mask>`;
    return `<defs>${cut}</defs><g mask="url(#${p}hm)">${body}</g><path d="${H.d}" fill="none" stroke="${KEY}" stroke-width="${H.kw}" stroke-linejoin="round"/>`;
  };
  const spannerOpen = (k, p, o, end) => {
    const full = k === 'full', tiny = k === 'tiny', m = tiny ? 1 : 1.1, r = o.r * m, j = o.j * (tiny ? 1 : 1.12), hw = o.hw * (tiny ? 1 : 1.2), len = o.len * .98, tilt = o.tilt ?? 12;
    const W = P => rot(P, o.dir, o.at[0], o.at[1]), T = P => pos(W(P)), pl = P => 'M' + W(P).map(q => f(q[0]) + ' ' + f(q[1])).join(' L');
    const line = (P, col, op, sw) => `<path d="${pl(P)}" fill="none" stroke="${col}" stroke-opacity="${op}" stroke-width="${sw}" stroke-linecap="round" stroke-linejoin="round"/>`;
    const L = len + (end === 'spud' ? 24 : 12), x1 = -r * 1.7;
    const tail = end === 'spud'
      ? [[-len * .5, -hw], [-L + hw * .5, -hw * .3], [-L, -hw * .12], [-L, hw * .12], [-L + hw * .5, hw * .3], [-len * .5, hw]]
      : [[-L + hw * .95, -hw], [-L + hw * .3, -hw * .72], [-L, -hw * .28], [-L, hw * .28], [-L + hw * .3, hw * .72], [-L + hw * .95, hw]];
    const shank = [[-r * .5, -hw * 1.45], [x1, -hw], ...tail, [x1, hw], [-r * .5, hw * 1.45]];
    const P2 = [T(shank), T(rot(headPts(r, j), -tilt))];
    let s = (o.dep ? wall(k, p, P2, o.dep) : '') + steelParts(k, p, P2, o.dep ? { ...o, shadow: false } : o);
    const gx = end === 'spud' ? -len * .5 + 4 : -L + hw * (end === 'hole' ? 2.5 : 1.7), gw = -r * 1.9 - gx;
    if (full) {
      const rib = [[gx + gw * .08, 0], [gx + gw * .92, 0]];
      s += `<path d="${pl([[gx - 6, 1], [-r * 1.75, 1], [-r * 1.75, hw - 4.2], [gx - 6, hw - 4.2]])} Z" fill="#000" opacity=".13"/>`;
      s += groove(k, W(rect(gx, -hw * .34, gw, hw * .68))) + line(rib.map(([x, y]) => [x + .6, y + 1]), '#000', .55, 1.8) + line(rib, '#cfd5dc', .8, 1.5);
      const hpts = headPts(r, j), rev = area(hpts) < 0, ins = offset(pos(hpts), -5.2), jaw = (rev ? ins.slice(-6).reverse() : ins.slice(0, 6)), R = P => rot(P, -tilt);
      s += line(R(jaw), '#fff', .55, 1.7);
      for (const sgn of [-1, 1]) for (let i = 0; i < 4; i++) { const x = r * (.22 + i * .2), y = sgn * (j + 5.2); s += line(R([[x, y], [x + 1.5, y + sgn * 4.5]]), '#14161a', .55, 1.2); }
      for (const [x, hh] of [[-r * 1.3, hw * 1.02], [-r * 1.46, hw * .92]]) s += line([[x, -hh + 4.5], [x, hh - 4.5]], '#14161a', .45, 1.4) + line([[x + 1.3, -hh + 4.5], [x + 1.3, hh - 4.5]], '#fff', .3, .9);
      s += [[[gx + 4, -hw * .66], [gx + 30, -hw * .52]], [[-r * 2.7, hw * .62], [-r * 1.95, hw * .5]], [[-r * 2.2, -hw * .6], [-r * 1.85, -hw * .68]], [[-r * .78, -r * .5], [-r * .25, -r * .78]], [[-r * .7, r * .56], [-r * .2, r * .74]], [[-r * .86, -r * .1], [-r * .55, r * .22]]].map(P => line(P, '#fff', .34, .8)).join('');
      const nick = (x, y, w, d) => `<path d="${pl([[x, y], [x + w, y], [x + w * .45, y + d]])} Z" fill="${KEY}"/>`;
      s += nick(-len * .62, -hw - .6, 5.5, 4.2) + nick(-r * 2.5, hw + .6, 6, -4.4) + nick(-len * .38, -hw - .6, 3.6, 3);
      if (end === 'spud') s += line([[-L + 3, 0], [-L + hw * 1.6, 0]], '#fff', .4, 1) + line([[-len * .5 - 2, -hw + 4.6], [-len * .5 - 2, hw - 4.6]], '#14161a', .4, 1.4);   // a worn tip, and the shoulder where the taper starts
    }
    if (end === 'hole' && !tiny) {
      const hr = hw * .36, c0 = [-L + hw * 1.15, 0], hole = W(Array.from({ length: 20 }, (_, i) => [c0[0] + hr * Math.cos(i * Math.PI / 10), c0[1] + hr * Math.sin(i * Math.PI / 10)])), hd = d2(hole);
      if (full) { const cc = W([c0])[0]; s += `<circle cx="${f(cc[0])}" cy="${f(cc[1])}" r="${f(hr * 1.3)}" fill="#3c4148" opacity=".55"/><circle cx="${f(cc[0])}" cy="${f(cc[1])}" r="${f(hr * 1.3)}" fill="none" stroke="#f1f4f7" stroke-opacity=".55" stroke-width="1"/><path d="${hd}" fill="#30343a"/>`; }
      HOLE = { d: hd, dep: full ? Math.max(2.4, Math.min(o.dep || 0, hr * 1.15)) : 0, kw: full ? 1.8 : 4 };
    }
    return s;
  };
  // grime for the single-ended spanner: the throat of the jaw, its neck, round the recess, and at the end of the handle
  const spannerGrime3 = (k, p, o, end) => {
    if (k !== 'full') return '';
    const r = o.r * 1.1, j = o.j * 1.12, hw = o.hw * 1.2, len = o.len * .98, tilt = o.tilt ?? 12, L = len + (end === 'spud' ? 24 : 12);
    const W = P => rot(P, o.dir, o.at[0], o.at[1]), pl = P => 'M' + W(P).map(q => f(q[0]) + ' ' + f(q[1])).join(' L');
    const st = (d, w, op = 1) => `<path d="${d}" fill="none" stroke="#000" stroke-width="${w}" stroke-opacity="${op}" stroke-linecap="round" stroke-linejoin="round"/>`;
    const hp = headPts(r, j), rev = area(hp) < 0, ins = offset(pos(hp), -6), jaw = (rev ? ins.slice(-6).reverse() : ins.slice(0, 6));
    const gx = end === 'spud' ? -len * .5 + 4 : -L + hw * (end === 'hole' ? 2.5 : 1.7), gw = -r * 1.9 - gx;
    let sh = st(pl(rot(jaw.slice(1, 5), -tilt)), 5) + st(pl([[-r * 1.38, -hw * .95 + 5], [-r * 1.38, hw * .95 - 5]]), 6, .9) + st(pl(rect(gx, -hw * .34, gw, hw * .68)) + ' Z', 2.6, .8);
    if (end === 'hole') { const cc = W([[-L + hw * 1.15, 0]])[0]; sh += `<circle cx="${f(cc[0])}" cy="${f(cc[1])}" r="${f(hw * .52)}" fill="none" stroke="#000" stroke-width="2.6"/>`; }
    if (end === 'spud') sh += st(pl([[-len * .5 - 3, -hw + 5], [-len * .5 - 3, hw - 5]]), 5, .8);
    if (end === 'round') sh += st(pl([[-L + hw * .9, -hw + 5.5], [-L + hw * .45, 0], [-L + hw * .9, hw - 5.5]]), 4, .7);
    return `<defs><filter id="${p}sg" x="-15%" y="-15%" width="130%" height="130%" color-interpolation-filters="sRGB"><feGaussianBlur in="SourceAlpha" stdDeviation="2" result="m"/><feTurbulence type="fractalNoise" baseFrequency=".045 .06" numOctaves="4" seed="31" result="n"/><feColorMatrix in="n" type="matrix" values="0 0 0 0 .07  0 0 0 0 .045  0 0 0 0 .03  6 0 0 0 -1.6" result="t"/><feComposite in="t" in2="m" operator="in"/></filter></defs><g filter="url(#${p}sg)" opacity=".7">${sh}</g>`;
  };
  const spannerDetail = (k, p, o, lv) => {
    if (k !== 'full' || !lv) return '';
    const r = o.r * 1.1, j = o.j * 1.12, hw = o.hw * 1.2, len = o.len * .98, tilt = o.tilt ?? 12, L = len + 12, x1 = -r * 1.7;
    const W = P => rot(P, o.dir, o.at[0], o.at[1]), pl = P => 'M' + W(P).map(q => f(q[0]) + ' ' + f(q[1])).join(' L');
    const line = (P, col, op, sw) => `<path d="${pl(P)}" fill="none" stroke="${col}" stroke-opacity="${op}" stroke-width="${sw}" stroke-linecap="round" stroke-linejoin="round"/>`;
    const emboss = P => line(P.map(([x, y]) => [x + .8, y + .9]), '#000', .3, 1.1) + line(P, '#fff', .34, 1);
    const R = P => rot(P, -tilt), gx = -L + hw * 2.5, gw = -r * 1.9 - gx;
    let s = '';
    // the head as a raised pad: one contour inside its outer edge, from jaw tip round the back to jaw tip
    const hpts = headPts(r, j), rev = area(hpts) < 0, ins = offset(pos(hpts), -10.5), outer = rev ? ins.slice(0, -6).reverse() : ins.slice(6);
    s += emboss(R(outer));
    // a shallow dish behind the throat
    const dc = W(R([[-r * .56, 0]]))[0];
    s += `<ellipse cx="${f(dc[0])}" cy="${f(dc[1])}" rx="${f(r * .2)}" ry="${f(r * .34)}" transform="rotate(${f(o.dir - tilt)} ${f(dc[0])} ${f(dc[1])})" opacity=".2" filter="url(#${p}blur)"/>`;
    // fillets where the handle flares into the head
    for (const sg of [-1, 1]) s += emboss([[x1 - 10, sg * (hw - 6.4)], [x1, sg * (hw - 6.4)], [-r * .95, sg * (hw * 1.3 - 6.6)]]);
    // the recess: a shadow under its top lip
    s += line([[gx + 1.2, -hw * .34 + 1.1], [gx + gw - 1.2, -hw * .34 + 1.1]], '#000', .55, 1.5);
    if (lv >= 3) {   // old red paint surviving where it is protected, down in the recess; chipped, dulled, the rib worn back to steel
      s += `<g filter="url(#${p}wear)" opacity=".8"><path d="${pl(rect(gx + 1.2, -hw * .34 + 1.2, gw - 2.4, hw * .68 - 2.4))} Z" fill="#8e1d13"/></g>`;
      s += line([[gx + 1.2, -hw * .34 + 1.1], [gx + gw - 1.2, -hw * .34 + 1.1]], '#000', .5, 1.5);
      const rib = [[gx + gw * .08, 0], [gx + gw * .92, 0]]; s += line(rib.map(([x, y]) => [x + .6, y + 1]), '#000', .5, 1.8) + line(rib, '#cfd5dc', .8, 1.5);
    }
    if (lv >= 2) {   // pits in the rust, two small dents
      const Rn = rng(77);
      for (const [cx0, cy0] of [[-r * 2.25, hw * .15], [-len * .63, -hw * .35], [-r * .45, r * .52], [-r * .3, -r * .66]]) for (let i = 0; i < 7; i++) {
        const a = Rn() * 6.283, d = Rn() * 7.5, q = W([[cx0 + Math.cos(a) * d, cy0 + Math.sin(a) * d * .6]])[0], rr = .55 + Rn() * .6;
        s += `<circle cx="${f(q[0] + .45)}" cy="${f(q[1] + .45)}" r="${f(rr * .8)}" fill="#fff" opacity=".3"/><circle cx="${f(q[0])}" cy="${f(q[1])}" r="${f(rr)}" fill="#1a0d08" opacity=".6"/>`;
      }
      for (const [x, y, a] of [[-len * .82, hw * .38, 20], [-r * .08, -r * .64, -30]]) { const q = W([[x, y]])[0]; s += `<g transform="rotate(${a} ${f(q[0])} ${f(q[1])})"><ellipse cx="${f(q[0])}" cy="${f(q[1])}" rx="3.2" ry="2" fill="#000" opacity=".3"/><path d="M${f(q[0] - 2.8)} ${f(q[1] + 1.2)} Q${f(q[0])} ${f(q[1] + 3.4)} ${f(q[0] + 2.8)} ${f(q[1] + 1.2)}" fill="none" stroke="#fff" stroke-opacity=".45" stroke-width=".8"/></g>`; }
    }
    return s;
  };
  const lift = (k, w, dep) => { const d = k === 'tiny' ? 0 : k === 'full' ? dep : dep * .85; return d ? { ...w, at: [w.at[0], w.at[1] - d * .55], dep: d } : w; };
  const wall = (k, p, parts, d) => {
    const full = k === 'full', dd = parts.map(P => `<path d="${d2(P)}"/>`).join('');
    return `<g transform="translate(${full ? 4 : 0} ${f(d + (full ? 7 : 4))})" opacity="${full ? .5 : .4}" filter="url(#${p}blur)">${dd}</g>`
      + `<g transform="translate(0 ${f(d)})"><g fill="${KEY}" stroke="${KEY}" stroke-width="${full ? 6 : 12}" stroke-linejoin="round">${dd}</g><g fill="#2d3036">${dd}</g>${full ? `<g filter="url(#${p}rust)" opacity=".5">${dd}</g>` : ''}</g>`
      + `<g transform="translate(0 ${f(d / 2)})" fill="#2d3036">${dd}</g>`;
  };
  let n = 0;
  const kind = px => px >= 40 ? 'full' : px >= 28 ? 'mid' : px >= 20 ? 'sm' : 'tiny';
  // BL: the outlines of B and L as plain shapes (font units, y up), set tight; after the typeface Ultra (Brian J. Bonislawsky /
  // Astigmatic, Apache License 2.0), reshaped when drawn: made taller and their outer corners cut. No font file is needed or shipped.
  const BL = { box: { x0: 41, x1: 3230, y0: 0, y1: 1473 }, cont: [
    [[1639,1067],[1635,1031],[1628,996],[1619,964],[1608,934],[1593,907],[1576,882],[1557,859],[1535,838],[1510,819],[1483,803],[1453,789],[1420,777],[1385,768],[1347,761],[1307,756],[1307,745],[1349,743],[1389,738],[1427,730],[1463,719],[1496,706],[1526,690],[1555,671],[1581,650],[1604,626],[1625,599],[1642,570],[1656,539],[1667,505],[1675,468],[1679,429],[1681,387],[1680,351],[1677,316],[1671,280],[1664,246],[1653,212],[1637,180],[1616,150],[1591,122],[1566,101],[1537,82],[1505,64],[1468,48],[1428,34],[1400,26],[1370,19],[1337,13],[1303,9],[1266,5],[1226,2],[1185,1],[1141,0],[1100,0],[1060,0],[1019,0],[978,0],[937,0],[897,0],[856,0],[815,0],[774,0],[734,0],[693,0],[652,0],[611,0],[571,0],[530,0],[489,0],[448,0],[408,0],[367,0],[326,0],[285,0],[245,0],[204,0],[163,0],[123,0],[82,0],[41,0],[41,37],[41,74],[41,111],[41,148],[41,186],[41,223],[41,260],[41,297],[41,334],[41,371],[82,373],[117,377],[145,384],[167,395],[184,409],[196,428],[203,453],[205,483],[205,522],[205,561],[205,600],[205,639],[205,678],[205,717],[205,756],[205,794],[205,833],[205,872],[205,911],[205,950],[205,989],[203,1019],[196,1044],[184,1064],[167,1079],[145,1089],[117,1096],[82,1101],[41,1102],[41,1139],[41,1176],[41,1213],[41,1250],[41,1288],[41,1325],[41,1362],[41,1399],[41,1436],[41,1473],[81,1473],[122,1473],[162,1473],[202,1473],[243,1473],[283,1473],[323,1473],[364,1473],[404,1473],[444,1473],[484,1473],[525,1473],[565,1473],[605,1473],[646,1473],[686,1473],[726,1473],[767,1473],[807,1473],[847,1473],[888,1473],[928,1473],[968,1473],[1008,1473],[1049,1473],[1089,1473],[1129,1473],[1170,1473],[1210,1473],[1255,1472],[1296,1470],[1335,1465],[1370,1459],[1403,1452],[1433,1442],[1473,1425],[1508,1406],[1539,1384],[1564,1360],[1585,1334],[1602,1305],[1616,1275],[1625,1243],[1632,1209],[1636,1175],[1639,1141],[1640,1106]],
    [[983,373],[1015,379],[1041,389],[1060,404],[1074,423],[1084,447],[1090,477],[1092,512],[1090,547],[1084,578],[1074,603],[1060,623],[1041,638],[1015,648],[983,655],[944,657],[907,657],[870,657],[832,657],[795,657],[795,616],[795,575],[795,534],[795,494],[795,453],[795,412],[795,371],[832,371],[870,371],[907,371],[944,371]],
    [[833,834],[871,834],[908,834],[946,834],[975,837],[999,844],[1020,856],[1036,874],[1048,894],[1056,917],[1061,942],[1063,969],[1061,995],[1056,1019],[1048,1041],[1036,1062],[1020,1080],[999,1092],[975,1100],[946,1102],[908,1102],[871,1102],[833,1102],[795,1102],[795,1064],[795,1025],[795,987],[795,949],[795,911],[795,872],[795,834]],
    [[2660,1101],[2626,1096],[2598,1089],[2576,1079],[2559,1064],[2548,1044],[2541,1019],[2538,989],[2538,950],[2538,912],[2538,873],[2538,835],[2538,796],[2538,757],[2538,719],[2538,680],[2538,641],[2538,603],[2538,564],[2538,526],[2538,487],[2538,448],[2538,410],[2538,371],[2578,371],[2618,371],[2658,371],[2698,371],[2738,371],[2758,372],[2776,373],[2792,376],[2807,379],[2820,384],[2832,391],[2842,401],[2851,413],[2859,427],[2865,443],[2870,462],[2874,484],[2877,509],[2879,538],[2880,570],[2880,606],[2919,606],[2958,606],[2997,606],[3036,606],[3075,606],[3113,606],[3152,606],[3191,606],[3230,606],[3230,566],[3230,525],[3230,485],[3230,444],[3230,404],[3230,364],[3230,323],[3230,283],[3230,242],[3230,202],[3230,162],[3230,121],[3230,81],[3230,40],[3230,0],[3190,0],[3150,0],[3110,0],[3069,0],[3029,0],[2989,0],[2949,0],[2909,0],[2869,0],[2828,0],[2788,0],[2748,0],[2708,0],[2668,0],[2628,0],[2587,0],[2547,0],[2507,0],[2467,0],[2427,0],[2387,0],[2346,0],[2306,0],[2266,0],[2226,0],[2186,0],[2146,0],[2105,0],[2065,0],[2025,0],[1985,0],[1945,0],[1905,0],[1864,0],[1824,0],[1784,0],[1784,37],[1784,74],[1784,111],[1784,148],[1784,186],[1784,223],[1784,260],[1784,297],[1784,334],[1784,371],[1825,373],[1860,377],[1888,384],[1910,395],[1927,409],[1939,428],[1946,453],[1948,483],[1948,522],[1948,561],[1948,600],[1948,639],[1948,678],[1948,717],[1948,756],[1948,794],[1948,833],[1948,872],[1948,911],[1948,950],[1948,989],[1946,1019],[1939,1044],[1927,1064],[1910,1079],[1888,1089],[1860,1096],[1825,1101],[1784,1102],[1784,1139],[1784,1176],[1784,1213],[1784,1250],[1784,1288],[1784,1325],[1784,1362],[1784,1399],[1784,1436],[1784,1473],[1824,1473],[1864,1473],[1904,1473],[1944,1473],[1984,1473],[2023,1473],[2063,1473],[2103,1473],[2143,1473],[2183,1473],[2223,1473],[2263,1473],[2302,1473],[2342,1473],[2382,1473],[2422,1473],[2462,1473],[2502,1473],[2542,1473],[2582,1473],[2621,1473],[2661,1473],[2701,1473],[2701,1436],[2701,1399],[2701,1362],[2701,1325],[2701,1288],[2701,1250],[2701,1213],[2701,1176],[2701,1139],[2701,1102]],
  ] };
  // The picks (board launcher-logo, rounds 14-32): letters a fifth taller with cut corners; the faint lens with a loose shard;
  // grime in the crevices; the single-ended spanner with a hanging hole, forged detail and a side wall three quarters of the cog's.
  const FIT = { cut: .24, tall: 1.2 }, SPANNER_DEPTH = 6.8, WORD = window.ICON_WORD;
  const svg = px => {
    const k0 = kind(px), k = k0 === 'sm' ? 'mid' : k0, p = 's' + (++n) + '_'; sm = k0 === 'sm';
    HOLE = null;
    const o = G.base(k), body = (window.ONLY_SPANNER ? '' : chunkyCog(k, p, o.c) + grime(k, p, o.c, 'crev') + (o.px ? (WORD ? `<path d="${WORD.px.map(([c, r, w, h]) => d2(rect(WORD.pxAt[0] + c * 16, WORD.pxAt[1] + r * 16, w * 16, h * 16))).join(' ')}" fill="#ffc62a"/>` : pxLetters(...o.px, '#ffc62a')) : fitStraight(k, p, o.c, WORD || BL, (WORD && WORD.fit) || FIT)) + lens(k, p, o.c, 1) + glass(k, p, o.c, 'shard'))
      + o.wr.map(w0 => lift(k, w0, SPANNER_DEPTH)).map(w => spannerOpen(k, p, w, 'hole') + spannerDetail(k, p, w, 1) + spannerGrime3(k, p, w, 'hole')).join('');
    return `<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 256 256" width="${px}" height="${px}" role="img" aria-label="Battle Lab icon, ${px} pixels"><defs>${defs(p, k)}</defs>${pierce(p, body)}</svg>`;
  };
  return { svg, SIZES: [16, 20, 24, 32, 40, 48, 64, 96, 128, 256] };
})();
if (typeof module !== 'undefined') module.exports = BattlelabIcon;
