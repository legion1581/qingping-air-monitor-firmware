'use strict';
// Qingping Air Monitor 2 UI, HTML/CSS/JS port for Cog (WPE WebKit). Same pages, geometry and
// animations as the Qt Quick app (qt/qml). Data comes from airsvc (/api/*), see cog/airsvc.
// Performance rules: animate transform/opacity only (compositor), use native scrolling for
// drags (scroll-snap), touch the DOM on data updates only when a value actually changed.

const S = { temp: 0, humi: 1, co2: 2, noise: 3, pm25: 4, pm10: 5, tvoc: 6, pmv: 7, press: 8, otemp: 9, ohumi: 10 };
const IC = {
  bt: '\ue1a7', btc: '\ue1a8',
  wifi: '', charge: '', chevron: '', history: '', back: '',
  bright: '', volume: '', alarm: '', settings: '', sun: '', info: ''
};
const EASE_OUT = 'cubic-bezier(.215,.61,.355,1)';
const app = document.getElementById('app');
let META = null, NOW = null;
let PAGER_BUSY = false;          // a page transition is running: hold DOM updates
let PAGER_CYCLE = () => {};       // run one page-cycling transition now (preview)

// ---------- small DOM helpers ----------
function el(tag, cls, parent, css, text) {
  const e = document.createElement(tag);
  if (cls) e.className = cls;
  if (css) Object.assign(e.style, css);
  if (text !== undefined) e.textContent = text;
  if (parent) parent.appendChild(e);
  return e;
}
const px = v => v + 'px';
function T(parent, x, y, size, text, extra) {
  const e = el('div', 't' + (extra && extra.cls ? ' ' + extra.cls : ''), parent,
               Object.assign({ left: px(x), top: px(y), fontSize: px(size) }, extra && extra.css), text);
  return e;
}
function setText(e, s) { if (e._t !== s) { e._t = s; e.textContent = s; } }
function setBg(e, c) { if (e._c !== c) { e._c = c; e.style.backgroundColor = c; } }
function setColor(e, c) { if (e._fc !== c) { e._fc = c; e.style.color = c; } }
function show(e, on) { e.classList.toggle('off', !on); }
function dim(hex) {
  const n = parseInt(hex.slice(1), 16), f = 0.667;
  const r = Math.round((n >> 16) * f), g = Math.round(((n >> 8) & 255) * f), b = Math.round((n & 255) * f);
  return `rgb(${r},${g},${b})`;
}
const get = url => fetch(url, { cache: 'no-store' }).then(r => r.json());

// press feedback + tap; the tap itself comes from the synthesized click
function tap(e, fn) {
  let x0 = 0, y0 = 0;
  e.addEventListener('touchstart', ev => { const t = ev.touches[0]; x0 = t.clientX; y0 = t.clientY; e.classList.add('down'); }, { passive: true });
  e.addEventListener('touchmove', ev => { const t = ev.touches[0];
    if (Math.abs(t.clientX - x0) > 12 || Math.abs(t.clientY - y0) > 12) e.classList.remove('down'); }, { passive: true });
  e.addEventListener('touchend', () => e.classList.remove('down'), { passive: true });
  e.addEventListener('touchcancel', () => e.classList.remove('down'), { passive: true });
  e.addEventListener('click', ev => { ev.stopPropagation(); fn(ev); });
  return e;
}
function iconButton(parent, x, y, size, icon, iconSize, fn, base) {
  const b = el('div', 'btn', parent, { left: px(x), top: px(y), width: px(size), height: px(size) });
  if (base) b.style.background = base;
  el('div', 'ic', b, { fontSize: px(iconSize) }, icon);
  return tap(b, fn);
}

// data bindings: run on every /api/now update
const binds = [];
function bind(fn) { binds.push(fn); if (NOW) fn(NOW); return fn; }
function unbind(list) { list.forEach(fn => { const i = binds.indexOf(fn); if (i >= 0) binds.splice(i, 1); }); }
// a tile can show the Home Assistant pressure instead (Settings > Home Assistant > Extra tile, NOW.x):
// airsvc records it as sensor S.press, so the tile, About and History use that sensor
const isX = s => !!(NOW && NOW.x && NOW.x.on && NOW.x.slot === s);
const real = s => isX(s) ? S.press : s;
const txt = s => NOW ? NOW.s[real(s)].t : '';
const col = s => NOW ? NOW.s[real(s)].c : '#808080';
const sName = s => META.sensors[real(s)].name;
const sUnit = s => isX(s) ? (NOW.x.u || META.sensors[S.press].unit) : META.sensors[s].unit;

// 1 s clock
const clocks = [];
// d: a Date shifted to the Panel's local time (read with getUTC*), see localNow()
const localNow = () => new Date(Date.now() + (NOW && NOW.tzoff ? NOW.tzoff * 1000 : 0));
const use24 = () => typeof SET === 'undefined' || !SET || SET.clock24 !== '0';
function hm(d, ampm) {
  const h = d.getUTCHours(), m = String(d.getUTCMinutes()).padStart(2, '0');
  if (use24()) return `${h}:${m}`;
  return `${h % 12 || 12}:${m}` + (ampm === false ? '' : (h < 12 ? ' AM' : ' PM'));
}
setInterval(() => { const d = localNow(); clocks.forEach(fn => fn(d)); }, 1000);

// ---------- page stack (push slides in from the right over the page below, which darkens) ----------
const stack = [];
let busy = false;
// The new page is painted once (two frames) before it slides, so its first paint never lands
// inside the animation; the page below stays painted (only moved) so "back" has nothing to redraw.
const afterPaint = fn => requestAnimationFrame(() => requestAnimationFrame(fn));
// A sub page slides in over the screen below, which stays put and darkens under a shade. Moving
// the screen below instead (a parallax) cost WebKit a repaint of every home page, 200-350 ms at
// the start and again at the end of each such animation.
const shade = el('div', 'shade');
function push(scr) {
  if (busy) return;
  busy = true;
  scr.style.transform = 'translateX(720px)';
  app.appendChild(shade);
  app.appendChild(scr);
  stack.push(scr);
  afterPaint(() => {
    scr.style.transform = '';
    const a = scr.animate([{ transform: 'translateX(720px)' }, { transform: 'none' }], { duration: 280, easing: EASE_OUT });
    shade.animate([{ opacity: 0 }, { opacity: 0.5 }], { duration: 280, easing: EASE_OUT, fill: 'forwards' });
    a.onfinish = () => { busy = false; };
  });
}
function pop() {
  if (busy || stack.length < 2) return;
  busy = true;
  const top = stack.pop();
  shade.getAnimations().forEach(a => a.cancel());
  shade.animate([{ opacity: 0.5 }, { opacity: 0 }], { duration: 280, easing: EASE_OUT, fill: 'forwards' });
  const a = top.animate([{ transform: 'none' }, { transform: 'translateX(720px)' }],
                        { duration: 280, easing: EASE_OUT, fill: 'forwards' });
  a.onfinish = () => {
    top.remove(); if (top._dispose) top._dispose();
    // the shade goes back under the new top page (or away on the home screen)
    shade.getAnimations().forEach(x => x.cancel());
    if (stack.length > 1) { app.insertBefore(shade, stack[stack.length - 1]); shade.style.opacity = 0.5; }
    else { shade.remove(); shade.style.opacity = 0; }
    busy = false;
  };
}

function subPage(title, rightIcon, onRight) {
  const scr = el('div', 'screen sub');
  iconButton(scr, 30, 30, 60, IC.back, 28, pop);
  T(scr, 121, 42, 30, title, { cls: 'title' });
  if (rightIcon) tap(T(scr, 640, 35, 40, rightIcon, { cls: 'ic' }), onRight);
  const body = el('div', 'body', scr);
  return { scr, body };
}

// ---------- pixel shift: LCD image retention ----------
// A UI that stays still for hours (white figures on black) can leave a faint ghost on the LCD. Every
// minute the whole picture moves by one pixel along a slow loop within +-3 px, too little to notice.
// Skipped while a page moves (a transform change then would cost a frame).
const SHIFT_PATH = (() => {
  const p = [];
  for (let k = 0; k < 24; k++) {
    const a = k / 24 * 2 * Math.PI;
    p.push([Math.round(3 * Math.cos(a)), Math.round(3 * Math.sin(2 * a))]);
  }
  return p;
})();
let shiftStep = 0;
function pixelShift(now) {
  const on = SET && SET.pixel_shift !== '0';
  if (!on) { app.style.left = app.style.top = ''; return; }
  if (PAGER_BUSY || busy) return;
  if (now !== true) shiftStep = (shiftStep + 1) % SHIFT_PATH.length;
  const [x, y] = SHIFT_PATH[shiftStep];
  app.style.left = x ? px(x) : ''; app.style.top = y ? px(y) : '';   // not a transform: see #app in app.css
}

// ---------- header + home pager ----------
function buildHome() {
  const home = el('div', 'screen', app);
  const pager = el('div', null, home);
  pager.id = 'pager';
  // the Phone page is there only while the phone is on (Settings > Phone reloads the UI)
  const order = ['air', 'weather'].concat(SET && SET.phone === '1' ? ['phone'] : [], ['settings']);
  const pages = { air: buildAir(), weather: buildWeather(), settings: buildSettings() };
  if (order.includes('phone')) pages.phone = buildPhone();
  for (const k of order) { pages[k].dataset.name = k; pager.appendChild(pages[k]); }
  home.appendChild(WX.fxEl);                       // weather effects: above the pages, below the header

  const hdr = el('div', null, home); hdr.id = 'hdr';
  hdr.className = 'gst';                          // items placed by margins in one grid cell (no layers)
  const at = (x, y) => ({ left: 'auto', top: 'auto', marginLeft: px(x), marginTop: px(y) });
  const wifi = T(hdr, 0, 0, 40, IC.wifi, { cls: 'ic', css: at(22, 16) });
  const clock = T(hdr, 0, 0, 30, hm(localNow()), { css: at(68, 18) });
  // Bluetooth: dim = on, white = Home Assistant uses the proxy, linked glyph = a device is connected
  const bt = T(hdr, 0, 0, 34, IC.bt, { cls: 'ic', css: at(64, 19) });
  const pct = el('div', 't', hdr, { justifySelf: 'end', marginRight: '86px', marginTop: '22px', fontSize: '24px',
                                    color: 'rgba(255,255,255,.8)' });
  const batt = el('div', 'batt gst', hdr), level = el('b', null, batt);
  // charging: a bolt inside the battery (as on a phone), so it shows with or without the percentage
  const chg = el('div', 'ic bolt', batt, null, IC.charge);
  el('div', null, hdr, { marginLeft: '693px', marginTop: '31px', width: '3px', height: '10px', borderRadius: '1px', background: '#fff' });
  const dots = el('div', null, home); dots.id = 'dots';
  const dot = order.map(() => el('i', null, dots));
  clocks.push(d => setText(clock, hm(d)));
  bind(n => {
    show(wifi, n.wifi > 0); show(bt, n.bt > 0);
    setText(bt, n.bt === 3 ? IC.btc : IC.bt);
    const bo = n.bt > 1 ? '1' : '.45';
    if (bt.style.opacity !== bo) bt.style.opacity = bo;
    const cx = px(n.bt > 0 ? 106 : 68);
    if (clock.style.marginLeft !== cx) clock.style.marginLeft = cx;
    show(chg, !!n.charging);
    show(pct, !!(SET && SET.batt_pct === '1')); setText(pct, n.battery >= 0 ? n.battery + '%' : '');
    const w = px(2 + 36 * Math.max(0, n.battery) / 100);
    if (level.style.width !== w) level.style.width = w;
    setBg(level, n.battery <= 20 && !n.charging ? '#ff4040' : '#22dd66');
  });

  let current = 'air', ci = 0;                   // page on screen: name, index in order
  function setCurrent(i) {
    ci = i; current = order[i];
    HOME_PAGE = current;
    dot.forEach((d, j) => d.classList.toggle('on', j === i));
    pageShown.forEach(fn => fn(current));
  }
  // Swipe pager, stock-like: a short drag (FLIP px) or a quick flick turns the page; the pages
  // loop (air, weather, settings). At rest all three pages are stacked on screen (the current one
  // on top), so every page stays painted: WebKit keeps no tiles for pages waiting off screen, and
  // painting one inside a swipe drops frames. A swipe only moves the page coming in (and moves the
  // other waiting page out of its way); the stacking order changes only once a swipe has ended.
  // Transform only (compositor).
  const FLIP = 60, FLICK = 0.35, ANIM = 260;     // px, px/ms, ms
  // frame log (journalctl -u qpam-ui): main-thread frame times while pages move
  const fl = {
    ft: [], lt: 0, run: false,
    start() { this.ft = []; this.lt = 0; if (this.run) return; this.run = true;
              const tick = ts => { if (this.lt) this.ft.push(ts - this.lt); this.lt = ts; if (this.run) requestAnimationFrame(tick); };
              requestAnimationFrame(tick); },
    stop(what) {
      this.run = false;
      const ft = this.ft;
      if (ft.length) console.log(`${what}: ${ft.length} frames, avg ${(ft.reduce((x, y) => x + y, 0) / ft.length).toFixed(1)} ms, ` +
        `worst ${Math.max(...ft).toFixed(0)} ms, ${ft.filter(x => x > 30).length} over 30 ms` +
        ` at ${ft.map((x, k) => x > 30 ? k : -1).filter(k => k >= 0).join(',')}`);
    },
  };
  const nb = s => (ci + s + order.length) % order.length;   // s = 1: next (comes in from the right)
  let x0 = 0, y0 = 0, t0 = 0, dx = 0, lastX = 0, lastT = 0, vx = 0, drag = 0, anim = false, moved = false, side = 1;
  // off: offset of the page on screen; ms: animate (number = ms with EASE_OUT, or a CSS timing string)
  const place = (off, ms) => {
    if (off) side = off < 0 ? 1 : -1;
    const moving = !!(off || ms), nx = nb(1), pv = nb(-1);
    order.forEach((k, i) => {
      const p = pages[k];
      let x = 0;                                       // at rest: stacked
      if (i === ci) x = off;
      else if (moving && i === nx) x = side > 0 ? 720 + off : 720;
      else if (moving && i === pv) x = side < 0 ? -720 + off : 0;
      const tr = ms ? `transform ${typeof ms === 'string' ? ms : ms + 'ms ' + EASE_OUT}` : 'none';
      if (p.style.transition !== tr) p.style.transition = tr;
      p.style.transform = `translate3d(${x}px,0,0)`;
      // stacking: current on top, then the page coming in (from the side being dragged
      // towards), then the other neighbour, then the rest. Every page needs its own level:
      // with 4 pages, a parked page that tied with the incoming one was drawn over it
      // (later in the DOM) and showed up instead of it for the whole swipe.
      const inc = side > 0 ? nx : pv;
      const z = String(i === ci ? 4 : i === inc ? 3 : (i === nx || i === pv) ? 2 : 1);
      if (p.style.zIndex !== z) p.style.zIndex = z;
      if (p.style.visibility) p.style.visibility = '';
    });
    // weather effects: started once the weather page has settled on screen (they fade in), and
    // dropped only after it has left (never during a swipe: building/removing them stalls a frame)
    if (!off && !ms) { wxVisible(current === 'weather'); wxDim(false); }
    else if (current === 'weather') wxDim(true);     // swiping away: effects off (an opacity-0 layer is not drawn)
  };
  place(0, 0);
  setCurrent(0);
  // x, y in screen px, ts in this page's performance.now() time
  function pStart(x, y, ts) {
    if (anim) return;
    x0 = lastX = x; y0 = y; t0 = lastT = ts;
    dx = 0; vx = 0; drag = 0; moved = false;
  }
  function pMove(x, y, ts) {                       // true: the pager owns this drag
    if (anim || drag < 0) return false;
    const mx = x - x0, my = y - y0;
    if (!drag) {                                   // lock direction after 10 px
      if (Math.abs(mx) < 10 && Math.abs(my) < 10) return false;
      drag = Math.abs(mx) > Math.abs(my) ? 1 : -1;
      if (drag < 0) return false;
      moved = true;
      PAGER_BUSY = true;                           // no data updates (repaints) while a page moves
      fl.start();
    }
    const dt = ts - lastT;
    if (dt > 0) vx = 0.6 * vx + 0.4 * (x - lastX) / dt;
    lastX = x; lastT = ts;
    dx = mx; place(dx, 0);
    return true;
  }
  pager.addEventListener('touchstart', e => { const t = e.touches[0]; pStart(t.clientX, t.clientY, e.timeStamp); }, { passive: true });
  pager.addEventListener('touchmove', e => {
    const t = e.touches[0];
    if (pMove(t.clientX, t.clientY, e.timeStamp)) e.preventDefault();
  }, { passive: false });
  function release() {
    if (drag !== 1) { drag = 0; return; }
    drag = 0;
    const stale = performance.now() - lastT > 80 ? 0 : vx;    // finger rested before lifting: no flick
    const dir = (dx <= -FLIP || stale <= -FLICK) && dx < 0 ? 1 : (dx >= FLIP || stale >= FLICK) && dx > 0 ? -1 : 0;
    const tgt = nb(side);
    anim = true;
    place(-dir * 720, ANIM);
    const from = current;
    setTimeout(() => {
      if (dir) setCurrent(tgt);
      place(0, 0); anim = false; PAGER_BUSY = false;
      fl.stop(`swipe ${from}->${current}`);
    }, ANIM + 20);
  }
  pager.addEventListener('touchend', release, { passive: true });
  pager.addEventListener('touchcancel', release, { passive: true });
  // a drag must never end as a tap on a card or button underneath
  pager.addEventListener('click', e => { if (moved) { e.stopPropagation(); e.preventDefault(); moved = false; } }, true);

  // page cycling (Settings > Page cycling): air <-> weather on a timer with a transition.
  // Smoothness: the target page is painted first (behind the current one, fully opaque), the
  // weather effects fade out and stay off, and data updates wait (PAGER_BUSY) until it is done;
  // only then do both pages animate, transform/opacity only (compositor).
  const PERSP = '1500px';
  const TR = {
    fade:  { ms: 1300, e: 'cubic-bezier(.4,0,.2,1)', top: 1,
             b: [{ opacity: 0.01 }, { opacity: 1 }] },
    slide: { ms: 850, e: 'cubic-bezier(.45,0,.2,1)',
             a: [{ transform: 'translate3d(0,0,0)' }, { transform: 'translate3d(-720px,0,0)' }],
             b: [{ transform: 'translate3d(720px,0,0)' }, { transform: 'translate3d(0,0,0)' }] },
    rise:  { ms: 900, e: 'cubic-bezier(.3,0,.12,1)', top: 1, dim: .75,
             a: [{ transform: 'scale(1)' }, { transform: 'scale(.9)' }],
             b: [{ transform: 'translate3d(0,720px,0)' }, { transform: 'translate3d(0,0,0)' }] },
    zoom:  { ms: 950, e: 'cubic-bezier(.4,0,.2,1)', top: 1, dim: 1,
             a: [{ transform: 'scale(1)' }, { transform: 'scale(.86)' }],
             b: [{ transform: 'scale(1.15)', opacity: 0.01 }, { transform: 'scale(1)', opacity: 1 }] },
    // cube and flip: a page is cut from the moment it turns its back to the viewer.
    // backface-visibility cannot do it here: WebKit flattens a page's composited children
    // (cards, scrollers), and those never count as turned away, so they showed up mirrored
    // (flip) or as a wall over the new page (cube). Keyframe offsets are in eased progress
    // (effect easing), so the cuts sit exactly where the geometry turns: flip at 1/2; cube
    // (perspective 1500 px from the centre) at 0.884 for the old page, 0.116 for the new one.
    // Cube cuts by scaling the page to 0 (transform only; WebKit skips a layer it cannot invert):
    // an opacity cut (.001 <-> 1) made WebKit set up / drop an offscreen surface for the page
    // right there (~80 ms frames), and a jump far off screen kept its tiles updated (30 fps).
    // Flip keeps opacity: its cut falls where the page is edge-on and it measured clean.
    cube:  { ms: 1100, e: 'cubic-bezier(.45,0,.25,1)', d3: 1,
             a: [{ transformOrigin: '100% 50%', transform: 'translate3d(0,0,0) rotateY(0deg)' },
                 { transformOrigin: '100% 50%', transform: 'translate3d(-636.5px,0,0) rotateY(-79.56deg)', offset: .884 },
                 { transformOrigin: '100% 50%', transform: 'translate3d(-636.5px,0,0) rotateY(-79.56deg) scale(0)', offset: .884 },
                 { transformOrigin: '100% 50%', transform: 'translate3d(-720px,0,0) rotateY(-90deg) scale(0)' }],
             b: [{ transformOrigin: '0% 50%', transform: 'translate3d(4000px,0,0) rotateY(90deg)' },
                 { transformOrigin: '0% 50%', transform: 'translate3d(4000px,0,0) rotateY(79.56deg)', offset: .116 },
                 { transformOrigin: '0% 50%', transform: 'translate3d(636.5px,0,0) rotateY(79.56deg)', offset: .116 },
                 { transformOrigin: '0% 50%', transform: 'translate3d(0,0,0) rotateY(0deg)' }] },
    flip:  { ms: 1100, e: 'cubic-bezier(.45,0,.25,1)', d3: 1,
             a: [{ transform: 'rotateY(0deg)', opacity: 1 }, { transform: 'rotateY(-90deg)', opacity: 1, offset: .5 },
                 { transform: 'rotateY(-90deg)', opacity: .001, offset: .5 }, { transform: 'rotateY(-180deg)', opacity: .001 }],
             b: [{ transform: 'rotateY(180deg)', opacity: .001 }, { transform: 'rotateY(90deg)', opacity: .001, offset: .5 },
                 { transform: 'rotateY(90deg)', opacity: 1, offset: .5 }, { transform: 'rotateY(0deg)', opacity: 1 }] },
  };
  const TR_KEYS = Object.keys(TR);
  // black layer between the pages: darkens the old page (cheaper than fading the whole page)
  const dim = el('div', null, pager, { position: 'absolute', inset: 0, background: '#000', opacity: 0, visibility: 'hidden',
                                       willChange: 'opacity', pointerEvents: 'none' });
  function cycleTo(i, how) {
    if (anim || drag > 0 || i === ci) return;
    if (how === 'random') how = TR_KEYS[Math.floor(Math.random() * TR_KEYS.length)];
    const t = TR[how];
    if (!t) { setCurrent(i); place(0, 0); return; }
    anim = true; PAGER_BUSY = true;
    const A = pages[order[ci]], B = pages[order[i]];
    wxHold(true);                                  // effects fade out and stay off
    // 1. paint the target behind the current page
    Object.assign(B.style, { transition: 'none', transform: 'translate3d(0,0,0)', visibility: '', zIndex: 1, opacity: '' });
    A.style.zIndex = 2;
    order.forEach((k, j) => { if (j !== ci && j !== i) pages[k].style.visibility = 'hidden'; });  // no other page may show through (cube, zoom)
    const put = (p, kf) => { if (kf) Object.assign(p.style, kf[0]); };
    setTimeout(() => {
      // 2. both pages in their start state (layers, 3D set up now, not on the first moving frame)
      if (t.d3) pager.style.perspective = PERSP;
      B.style.zIndex = t.top ? 3 : 1;
      put(B, t.b); put(A, t.a);
      if (t.dim) Object.assign(dim.style, { zIndex: 2, visibility: '', opacity: 0.001 });
      setTimeout(() => afterPaint(() => {
      // 3. animate
      const o = { duration: t.ms, easing: t.e, fill: 'both' };
      const an = [B.animate(t.b, o)];
      fl.start();
      if (t.a) an.push(A.animate(t.a, o));
      if (t.dim) an.push(dim.animate([{ opacity: 0.001 }, { opacity: t.dim }], o));
      an[0].onfinish = () => {
        // 4. hand over in one frame: new current page in place, animations dropped
        setCurrent(i);
        place(0, 0);
        [A, B].forEach(p => { p.style.zIndex = ''; });
        pager.style.perspective = '';
        [A, B].forEach(p => { p.style.opacity = ''; p.style.transformOrigin = ''; });
        Object.assign(dim.style, { visibility: 'hidden', opacity: 0, zIndex: '' });
        an.forEach(x => x.cancel());
        fl.stop(`transition ${how}`);
        anim = false; PAGER_BUSY = false;
        wxHold(false);
        place(0, 0);
      };
      }), 150);
    }, 260);
  }
  PAGER_CYCLE = how => { if (stack.length > 1) popTo(0); setTimeout(() => cycleTo(order.indexOf(current === 'weather' ? 'air' : 'weather'), how), 400); };
  let lastCycle = Date.now();
  setInterval(() => {
    const t = Date.now();
    const every = Math.max(5, +(SET && SET.cruise_s) || 30) * 1000;
    // in use (sub-page, settings, saver, a message...): start counting again afterwards
    if (!SET || SET.cruise !== '1' || stack.length > 1 || SAVER.on || OTAUI.on || anim || drag > 0 || current === 'settings' ||
        (NOW && NOW.screen_off) || !wxReady() || document.querySelector('.modal')) { lastCycle = t; return; }
    // touched lately: wait until the Panel has been left alone for a while
    if (t - SAVER.last < Math.max(every, 30000) || t - lastCycle < every) return;
    lastCycle = t;
    cycleTo(order.indexOf(current === 'air' ? 'weather' : 'air'), SET.cruise_fx || 'fade');
  }, 500);

  // top button: back to the air page from anywhere
  // back to a home page (default: the air page), closing every sub-page; no animation
  goHomePage = name => {
    while (stack.length > 1) { const t = stack.pop(); t.remove(); if (t._dispose) t._dispose(); }
    shade.getAnimations().forEach(a => a.cancel());
    shade.remove(); shade.style.opacity = 0;
    busy = false;
    const i = name ? order.indexOf(name) : 0;
    if (i < 0) return;
    if (anim) { if (name) setTimeout(() => goHomePage(name), 300); return; }   // a page is moving: once it stops
    if (ci === i) return;
    setCurrent(i);
    place(0, 0);
  };
  stack.push(home);
}

// ---------- air page: big card + ring of 7 small cards ----------
// ring path (card centres, ring-local): hidden slot above the grid -> left column down ->
// right column up -> back; slots at k/7 like the QML PathView with PathPercent.
const PATH = [[330, -50, 0], [160, -50, 170 / 270 / 7], [160, 50, 1 / 7], [160, 170, 2 / 7], [160, 290, 3 / 7],
              [500, 290, 4 / 7], [500, 170, 5 / 7], [500, 50, 6 / 7], [500, -50, 6 / 7 + 100 / 270 / 7], [330, -50, 1]];
function pointAt(f) {
  f = ((f % 1) + 1) % 1;
  for (let i = 0; i < PATH.length - 1; i++) {
    const [x0, y0, f0] = PATH[i], [x1, y1, f1] = PATH[i + 1];
    if (f >= f0 && f <= f1) { const u = f1 > f0 ? (f - f0) / (f1 - f0) : 0; return [x0 + (x1 - x0) * u, y0 + (y1 - y0) * u]; }
  }
  return [PATH[0][0], PATH[0][1]];
}
const cardTr = ([x, y]) => `translate(${x - 160}px,${y - 50}px)`;

function buildAir() {
  const page = el('div', 'page');
  let current = S.temp;
  const sec = () => (current === S.temp || current === S.humi) ? S.pmv : -1;

  const clip = el('div', 'abs', page); clip.id = 'mainclip';
  const main = el('div', 'gst', clip); main.id = 'main';   // children stacked in one grid cell, placed by margins
  const bar = el('div', null, main); bar.id = 'mainbar';
  const row = el('div', null, main, { marginLeft: '69px', display: 'flex', alignItems: 'flex-start', gap: '22px' });
  const num = el('div', 'din', row, { fontSize: '200px', lineHeight: 'normal', marginTop: '-38px', whiteSpace: 'nowrap' });
  const nu = el('div', null, row, { height: '152px', display: 'flex', flexDirection: 'column', justifyContent: 'space-between' });
  const name = el('div', 'med', nu, { fontSize: '36px', color: 'rgba(254,254,254,.6)', lineHeight: 'normal', whiteSpace: 'nowrap' });
  const unit = el('div', null, nu, { fontSize: '36px', color: 'rgba(254,254,254,.6)', lineHeight: 'normal', whiteSpace: 'nowrap' });
  tap(num, () => openAbout(real(current)));
  // tap areas 12 px larger all round by padding + negative margin (a ::after hit area needs a positioned parent)
  const lv = el('div', null, main, { marginLeft: '62px', marginTop: '160px', height: '70px', padding: '12px', display: 'flex', alignItems: 'center' });
  const lvText = el('div', null, lv, { fontSize: '30px', color: 'rgba(255,255,255,.6)', whiteSpace: 'nowrap' });
  const lvChev = el('div', 'ic', lv, { fontSize: '40px', color: 'rgba(255,255,255,.5)' }, IC.chevron);
  tap(lv, () => openAbout(real(current)));
  const sr = el('div', 'main-sr', main, { marginRight: '-22px', marginTop: '160px', height: '70px', padding: '12px', display: 'flex', alignItems: 'center', gap: '10px' });
  const srName = el('div', null, sr, { fontSize: '30px', whiteSpace: 'nowrap' });
  const srVal = el('div', null, sr, { fontSize: '30px', whiteSpace: 'nowrap' });
  el('div', 'ic', sr, { fontSize: '40px', color: 'rgba(255,255,255,.5)' }, IC.chevron);
  tap(sr, () => openHistory(S.pmv));
  const histBtn = iconButton(main, 580, 0, 80, IC.history, 52, () => openHistory(real(current)), '#222222');
  // outdoor (a Home Assistant sensor, Settings > Home Assistant): next to the indoor value
  const out = el('div', 'outv', main);
  el('div', 'ol', out, null, 'Outside');
  const outV = el('div', 'din ov', out);
  const outU = el('span', 'ou', out);

  function fillMain() {
    setText(name, sName(current)); setText(unit, sUnit(current));
    setText(num, txt(current)); setBg(bar, col(current));
    setText(lvText, NOW ? NOW.s[real(current)].lv : '');
    const o = NOW && NOW.out, ot = o && current === S.temp && o.ht, oh = o && current === S.humi && o.hh;
    show(out, !!(ot || oh));
    if (ot) { setText(outV, o.t); setText(outU, o.t === '--' ? '' : o.tu); }
    else if (oh) { setText(outV, o.h); setText(outU, o.h === '--' ? '' : '%'); }
    const s2 = sec();
    show(sr, s2 >= 0);
    if (s2 >= 0) { setText(srName, META.sensors[s2].name); setText(srVal, txt(s2)); setColor(srVal, col(s2)); }
  }

  const ring = el('div', 'abs', page); ring.id = 'ring';
  const cards = [];
  for (let i = 0; i < 7; i++) {
    const c = el('div', 'card', ring);
    // flat card: tint from --c (no separate translucent background element), contents in normal flow
    const bg = c, lb = el('div', 'lvbar', c);
    const v = el('div', 'din cv', c);
    const m = META.sensors[i];
    const cr = el('div', 'cr', c);
    const nm = el('div', 'med cn', cr, null, m.name);
    const un = el('div', 'cu', cr, null, m.unit);
    c.style.transform = cardTr(pointAt(((i - current + 7) % 7) / 7));
    c.style.opacity = i === current ? 0 : 1;
    tap(c, () => select(i));
    cards.push({ c, bg, lb, v, nm, un });
  }
  bind(() => {
    fillMain();
    cards.forEach((k, i) => {
      setText(k.v, txt(i)); const c = col(i); setBg(k.lb, c);
      if (k.bg._c !== c) { k.bg._c = c; k.bg.style.setProperty('--c', c); }
      setText(k.nm, sName(i)); setText(k.un, sUnit(i));
    });
  });

  function animateAlong(e, a, b) {
    const lo = Math.min(a, b), hi = Math.max(a, b), verts = [];
    for (let k = Math.floor(lo) - 1; k <= Math.ceil(hi) + 1; k++)
      for (const p of PATH) { const g = p[2] + k; if (g > lo + 1e-6 && g < hi - 1e-6 && !verts.includes(g)) verts.push(g); }
    verts.sort((p, q) => b > a ? p - q : q - p);
    const seq = [a, ...verts, b];
    e.getAnimations().forEach(x => x.finish());
    e.animate(seq.map(f => ({ transform: cardTr(pointAt(f)), offset: (f - a) / (b - a) })),
              { duration: 300, easing: 'ease-in-out' });
    e.style.transform = cardTr(pointAt(b));
  }
  function select(k) {
    if (k === current) return;
    const d = ((k - current) % 7 + 7) % 7;
    cards.forEach((card, i) => {
      const a = ((i - current + 7) % 7) / 7;
      animateAlong(card.c, a, d <= 3 ? a - d / 7 : a + (7 - d) / 7);
    });
    cards[current].c.style.opacity = 1;
    cards[k].c.style.opacity = 0;
    current = k;
    fillMain();
    main.getAnimations().forEach(x => x.cancel());
    main.animate([{ transform: `translateX(${d <= 3 ? -200 : 200}px)`, opacity: 0 }, { transform: 'none', opacity: 1 }],
                 { duration: 300 });
  }
  return page;
}

// ---------- about ----------
function openAbout(s) {
  if (s === S.humi) s = S.temp;
  const m = META.sensors[s];
  const { scr, body } = subPage('About ' + m.title);
  const sc = el('div', 'abs scroller-y', body, { left: 0, top: 0, width: '720px', height: '620px' });
  // flow-root: the band list's top margin stays inside (it collapsed through and pushed the value down behind the bands)
  const content = el('div', null, sc, { position: 'relative', display: 'flow-root', width: '720px', paddingBottom: '40px' });
  const mine = [];
  if (s === S.temp) {
    mine.push(...comfortChart(content));
  } else {
    content.style.minHeight = '620px';
    const v = T(content, 0, 18, 60, '', { cls: 'hc din' });
    T(content, 0, 82, 30, m.unit, { cls: 'hc', css: { opacity: .5 } });
    mine.push(bind(() => { setText(v, txt(s)); setColor(v, col(s)); }));
    const colm = el('div', null, content, { position: 'relative', marginTop: '170px', marginLeft: '30px', width: '660px', display: 'flex', flexDirection: 'column', gap: '30px' });
    m.bands.forEach((b, i) => {
      const r = el('div', null, colm, { position: 'relative', height: '50px', borderRadius: '25px', background: b.color, opacity: 0 });
      el('div', 't', r, { left: '30px', top: '50%', transform: 'translateY(-50%)', fontSize: '28px' }, b.name);
      el('div', 't', r, { left: 'auto', right: '30px', top: '50%', transform: 'translateY(-50%)', fontSize: '28px' }, b.range);
      r.animate([{ opacity: 0, transform: 'translateY(40px)' }, { opacity: 1, transform: 'none' }],
                { duration: 260, delay: 120 + i * 45, easing: EASE_OUT, fill: 'both' });
    });
    if (m.note) el('div', null, colm, { fontSize: '28px', opacity: .5 }, m.note);
    if (m.about) el('div', null, colm, { fontSize: '28px' }, m.about);
  }
  scr._dispose = () => unbind(mine);
  push(scr);
}

function comfortChart(root) {
  root.style.height = '800px';
  const cx = t => 80 + (t - 16) * 540 / 14, cy = h => 300 - h * 264 / 100;
  el('div', 'abs', root, { left: '64px', top: '26px', width: '12px', height: '12px', borderRadius: '6px', background: '#00e5ff' });
  T(root, 86, 16, 24, 'Temp and RH', { css: { opacity: .6 } });
  el('div', 'abs', root, { left: '64px', top: '52px', width: '12px', height: '12px', borderRadius: '3px', border: '2px solid #00c8f0' });
  T(root, 86, 44, 24, 'Comfortable Area', { css: { opacity: .6 } });
  const tv = T(root, 330, 14, 60, '', { cls: 'din', css: { color: '#00c8f0' } });
  T(root, 420, 18, 24, 'Temp', { css: { opacity: .6 } }); T(root, 420, 44, 24, '°C', { css: { opacity: .6 } });
  el('div', 'abs', root, { left: '480px', top: '22px', width: '2px', height: '50px', background: '#6a6a6a' });
  const hv = T(root, 500, 14, 60, '', { cls: 'din', css: { color: '#00c8f0' } });
  T(root, 590, 18, 24, 'RH', { css: { opacity: .6 } }); T(root, 590, 44, 24, '%', { css: { opacity: .6 } });

  const plot = el('div', 'abs', root, { left: 0, top: '90px', width: '720px', height: '360px' });
  const poly = [[20, 85], [23.6, 63], [26.4, 63], [26.4, 23], [20, 32], [20, 85]].map(([t, h]) => `${cx(t)},${cy(h)}`).join(' ');
  let svg = `<svg width="720" height="360" style="position:absolute;left:0;top:0">`;
  for (const h of [20, 30, 50, 85]) svg += `<rect x="80" y="${cy(h)}" width="540" height="1" fill="#3a3a3a"/>`;
  for (const t of [20, 26.5]) svg += `<rect x="${cx(t)}" y="36" width="1" height="264" fill="#3a3a3a"/>`;
  svg += `<rect x="79" y="36" width="2" height="265" fill="#6a6a6a"/><rect x="79" y="299" width="542" height="2" fill="#6a6a6a"/>`;
  svg += `<polygon points="${poly}" fill="rgba(0,184,230,.24)" stroke="#00c8f0" stroke-width="3" stroke-linejoin="round"/></svg>`;
  plot.innerHTML = svg;
  for (const h of [20, 30, 50, 85]) el('div', 't', plot, { left: 'auto', right: px(720 - 68), top: px(cy(h) - 14), fontSize: '24px', opacity: .6 }, String(h));
  for (const t of [20, 26.5]) el('div', 't', plot, { left: px(cx(t)), top: '310px', fontSize: '24px', opacity: .6, transform: 'translateX(-50%)' }, String(t));
  T(plot, 10, 2, 24, 'RH %', { css: { opacity: .6 } });
  T(plot, 580, 310, 24, 'Temp °C', { css: { opacity: .6 } });
  const mk = el('div', 'abs', plot, { left: 0, top: 0, transition: `transform 400ms ${EASE_OUT}` });
  el('div', 'abs', mk, { left: '-14px', top: '-14px', width: '28px', height: '28px', borderRadius: '14px', background: '#00e5ff', opacity: .27 });
  el('div', 'abs', mk, { left: '-7px', top: '-7px', width: '14px', height: '14px', borderRadius: '7px', background: '#00e5ff' });

  T(root, 30, 470, 28, '* Reference to ASHRAE-55', { css: { opacity: .5 } });
  el('div', 'abs', root, { left: '30px', top: '530px', width: '660px', fontSize: '28px' },
     'How warm a room feels depends on more than the air temperature: humidity, air movement, radiant heat, ' +
     'activity and clothing all play a part. The shaded area is the range most people find comfortable indoors.');
  return [bind(n => {
    setText(tv, txt(S.temp)); setText(hv, txt(S.humi));
    const t = Math.max(16, Math.min(30, n.s[S.temp].v)), h = n.s[S.humi].v;
    const tr = `translate(${cx(t)}px,${cy(h)}px)`;
    if (mk.style.transform !== tr) mk.style.transform = tr;
  })];
}

// ---------- history ----------
function openHistory(s) {
  const m = META.sensors[s];
  const { scr, body } = subPage(m.name + ' History', s === S.pmv ? '' : IC.info, () => openAbout(s));
  // with Outdoor on, temperature and humidity show two charts: indoor on top, outdoor below
  const o = NOW && NOW.out;
  const os = s === S.temp && o && o.ht ? S.otemp : s === S.humi && o && o.hh ? S.ohumi : -1;
  const split = os >= 0;
  let daily = false, sel = 0, first = true;

  const hr = el('div', 'abs', body, { left: '30px', top: 0, display: 'flex', gap: split ? '24px' : '30px', alignItems: 'flex-start' });
  function valueBox(label) {
    if (!split) return el('div', 'din', hr, { fontSize: '96px', lineHeight: 'normal', marginTop: '-14px', whiteSpace: 'nowrap' });
    const box = el('div', null, hr, { width: '262px' });
    el('div', null, box, { fontSize: '24px', opacity: .45, lineHeight: 'normal' }, label);
    return el('div', 'din', box, { fontSize: '64px', lineHeight: 'normal', marginTop: '-6px', whiteSpace: 'nowrap' });
  }
  const bigs = [valueBox('Indoor')];
  if (split) bigs.push(valueBox('Outdoor'));
  const side = el('div', null, hr, { paddingTop: '8px', display: 'flex', flexDirection: 'column', gap: split ? '14px' : '22px' });
  const sideFont = split ? '26px' : '30px';
  const when = el('div', null, side, { fontSize: sideFont, opacity: .35, lineHeight: 'normal', whiteSpace: 'nowrap' });
  el('div', null, side, { fontSize: sideFont, opacity: .35, lineHeight: 'normal' }, s === S.press && NOW && NOW.x && NOW.x.u ? NOW.x.u : m.unit);

  // one horizontal scroller for the page. Two charts sit in it one above the other, so they move as
  // one; two scrollers copying each other's position drift apart and cut each other's momentum
  const SY = 125, scroller = el('div', 'abs scroller-x hchart', null, { top: px(SY), height: px(split ? 372 : 357) });
  const wide = el('div', 'inner', scroller, { height: px(split ? 372 : 357),
    willChange: 'transform' });      // stays painted in full: the first scroll would wait for the bars off screen
  // the two panels are the scroller's own (opaque, fixed) background: cheaper than a see-through layer
  if (split) scroller.style.background = 'linear-gradient(#1c1c1c 162px, #000 162px, #000 172px, #1c1c1c 172px)';
  // one chart: bars; geometry in px inside the chart
  function makeChart(top, height, tTop, tH, labels, tag) {
    const inner = split ? el('div', 'abs', wide, { top: px(top - SY), right: 0, height: px(height) }) : wide;
    if (tag) el('div', 'htag', body, { top: px(top + 8) }, tag);
    return { inner, top, height, tTop, tH, labels, bars: [], hist: null };
  }
  const charts = split
    ? [makeChart(125, 162, 36, 104, false, 'Indoor'), makeChart(297, 200, 36, 104, true, 'Outdoor')]
    : [makeChart(125, 357, 30, 260, true, '')];
  body.appendChild(scroller);
  if (split) el('div', 'abs', body, { left: '670px', top: px(SY + 142), width: '20px', height: '50px', pointerEvents: 'none',   // rounded inner corners
    background: 'radial-gradient(circle at 0 0, transparent 20px, #000 20.5px) 0 0 / 20px 20px no-repeat, ' +
      'radial-gradient(circle at 0 20px, transparent 20px, #000 20.5px) 0 30px / 20px 20px no-repeat' });

  const pill = el('div', 'abs pill', body);
  const knob = el('div', 'knob', pill);
  ['24-hour', '30-day'].forEach((label, i) => {
    const op = el('div', 'opt', pill, { left: px(i * 330), fontSize: '30px' }, label);
    tap(op, () => { if (daily !== (i === 1)) { daily = i === 1; knob.style.transform = daily ? 'translateX(324px)' : 'none'; load(); } });
  });

  function header() {
    charts.forEach((c, k) => {
      const p = c.hist && c.hist.points[sel], big = bigs[k];
      if (!p || !p.ok) { setText(big, '--'); setColor(big, '#808080'); }
      else {
        setText(big, daily ? `${p.mt}-${p.vt}` : p.vt); setColor(big, p.c);
        if (split) big.style.fontSize = daily ? '50px' : '64px';
      }
    });
    const p = charts[0].hist && charts[0].hist.points[sel];
    setText(when, p ? p.when : '');
  }
  function select(i) {
    charts.forEach(c => {
      const a = c.bars[sel];
      if (a) { a.track.setAttribute('fill', c.grad); if (a.fill) setFill(a.fill, a.dimc, false); }
      const b = c.bars[i];
      if (b) { b.track.setAttribute('fill', c.gradSel); if (b.fill) setFill(b.fill, b.c, true); }
    });
    sel = i;
    header();
  }
  // A chart is two SVGs, the tracks + labels and the coloured fills (in the layer that grows), and one
  // tap handler: one layer each instead of four positioned divs per bar, which cost WebKit a frame
  // of 250 ms or more to lay out and composite on every open.
  const SVGNS = 'http://www.w3.org/2000/svg';
  function svgEl(tag, parent, attrs) {
    const e = document.createElementNS(SVGNS, tag);
    for (const k in attrs) e.setAttribute(k, attrs[k]);
    if (parent) parent.appendChild(e);
    return e;
  }
  // selected: drawn 2 px wider and taller with a white edge (the old div's 2 px border)
  function setFill(r, color, on) {
    const x = +r.dataset.x, y = +r.dataset.y, h = +r.dataset.h;
    r.setAttribute('fill', color);
    if (on) { r.setAttribute('x', x + 1); r.setAttribute('y', y + 1); r.setAttribute('width', 22); r.setAttribute('height', h + 2);
              r.setAttribute('rx', 9); r.setAttribute('stroke', '#fff'); r.setAttribute('stroke-width', 2); }
    else { r.setAttribute('x', x); r.setAttribute('y', y); r.setAttribute('width', 20); r.setAttribute('height', h);
           r.setAttribute('rx', 10); r.removeAttribute('stroke'); }
  }
  let gradN = 0;
  function renderChart(c) {
    const hist = c.hist, pts = hist.points, n = pts.length, W = Math.max(710, 30 + n * 40 + 20);
    const norm = v => Math.max(0, Math.min(1, (v - hist.lo) / (hist.hi - hist.lo)));
    const base = c.tTop + c.tH;
    c.inner.textContent = '';
    c.inner.style.width = px(W);
    c.W = W; wide.style.width = px(Math.max(...charts.map(k => k.W || 0)));
    const bg = svgEl('svg', c.inner, { width: W, height: c.height, class: 'hsvg' });
    const defs = svgEl('defs', bg, {});
    const id = 'hg' + (++gradN);
    [['', '#2c2c2c'], ['s', '#4a4a4a']].forEach(([k, top]) => {
      const g = svgEl('linearGradient', defs, { id: id + k, x1: 0, y1: 0, x2: 0, y2: 1 });
      svgEl('stop', g, { offset: 0, 'stop-color': top });
      svgEl('stop', g, { offset: 1, 'stop-color': '#1c1c1c' });
    });
    c.grad = `url(#${id})`; c.gradSel = `url(#${id}s)`;
    const fills = el('div', 'fills', c.inner, { width: px(W), height: px(c.height), transformOrigin: `0 ${base}px` });
    const fg = svgEl('svg', fills, { width: W, height: c.height, class: 'hsvg' });
    c.bars = pts.map((p, i) => {
      const x = W - 30 - (n - 1 - i) * 40 - 20;
      const track = svgEl('rect', bg, { x, y: c.tTop, width: 20, height: c.tH, rx: 10, fill: c.grad });
      let fill = null;
      const dimc = dim(p.c);
      if (p.ok) {
        const f1 = norm(p.v), f0 = daily ? norm(p.vmin) : 0, h = Math.max(20, (f1 - f0) * c.tH);
        fill = svgEl('rect', fg, {});
        Object.assign(fill.dataset, { x, y: base - f0 * c.tH - h, h });
        setFill(fill, dimc, false);
      }
      // labels stay HTML (a few per chart): SVG text makes WebKit drop its font caches when the page
      // closes, and the next open re-measures all its text (~200 ms)
      if (p.label && c.labels) el('div', 'blab', c.inner, { left: px(x + 10), top: px(base + 16) }, p.label);
      return { track, fill, c: p.c, dimc };
    });
    // bar i owns x_i - 10 .. x_i + 30 (x_i = W - 50 - 40 (n - 1 - i))
    c.inner.onclick = ev => {
      const X = ev.clientX - c.inner.getBoundingClientRect().left;
      const i = n - Math.ceil((W - 20 - X) / 40);
      if (i >= 0 && i < n) select(i);
    };
    // the scroller is right-to-left, so it starts at the newest bars without a forced layout
    if (!first) scroller.scrollLeft = 0;
    fills.animate([{ transform: 'scaleY(0)' }, { transform: 'none' }],
                  { duration: 450, easing: EASE_OUT, delay: first ? 150 : 0, fill: 'backwards' });
  }
  function render() {
    charts.forEach(renderChart);
    const pts = charts[0].hist.points;
    let last = pts.length - 1;
    while (last > 0 && !pts[last].ok && !(split && charts[1].hist.points[last] && charts[1].hist.points[last].ok)) last--;
    sel = -1; select(last);
    first = false;
  }
  function load() {
    const ss = split ? [s, os] : [s];
    Promise.all(ss.map(x => get(`api/history?s=${x}&d=${daily ? 1 : 0}`)))
      .then(hs => { hs.forEach((h, k) => { charts[k].hist = h; }); render(); });
  }
  load();
  push(scr);
}

// ---------- settings + Wi-Fi (airsvc /api/wifi/*, wpa_supplicant on Debian) ----------
const ICW = { lock: '\ue897', chev: '\ue5cc', refresh: '\ue5d5', back: '\ue14a', eye: '\ue8f4',
              eyeOff: '\ue8f5', shift: '\ue5d8', caps: '\ue318', ok: '\ue86c', err: '\ue001' };
const enc = encodeURIComponent;
function listRow(parent, y, label, fn) {
  const r = el('div', 'row', parent, { top: px(y) });
  T(r, 30, 0, 30, label);
  el('div', 't ic', r, { right: '24px', fontSize: '40px', opacity: .5 }, ICW.chev);
  return tap(r, fn);
}
function wifiLabel(st) {
  if (!st || !st.available) return 'Unavailable';
  if (st.state === 'COMPLETED' && st.ssid) return st.ssid;
  return st.state === 'DISCONNECTED' || st.state === 'INACTIVE' || st.state === 'SCANNING' ? 'Not connected' : 'Connecting…';
}
// About: grouped label/value cards from /api/about, refreshed every 3 s while open
function aboutPage() {
  const { scr, body } = subPage('About');
  const sc = el('div', 'abs scroller-y', body, { left: 0, top: 0, width: '720px', height: '620px' });
  const list = el('div', null, sc, { position: 'relative', width: '720px', padding: '0 30px 40px' });
  const cells = {};
  function build(d) {
    d.sections.forEach(sec => {
      el('div', null, list, { fontSize: '24px', opacity: .45, margin: '22px 0 12px 24px', letterSpacing: '1px',
                              textTransform: 'uppercase' }, sec.title);
      const card = el('div', null, list, { background: '#1c1c1c', borderRadius: '20px', overflow: 'hidden' });
      sec.rows.forEach(([k, v], i) => {
        const r = el('div', null, card, { display: 'flex', alignItems: 'center', minHeight: '76px', padding: '12px 26px',
                                          borderTop: i ? '1px solid #2c2c2c' : 'none', gap: '20px' });
        el('div', null, r, { fontSize: '26px', opacity: .55, flex: '0 0 auto' }, k);
        cells[sec.title + '/' + k] = el('div', null, r, { fontSize: '26px', marginLeft: 'auto', textAlign: 'right',
                                                         wordBreak: 'break-word' }, v);
      });
    });
  }
  function update(d) {
    d.sections.forEach(sec => sec.rows.forEach(([k, v]) => { const c = cells[sec.title + '/' + k]; if (c) setText(c, v); }));
  }
  // Systems: the A/B slots and the factory firmware in the recovery partition
  // (the slots' versions are read once per boot, so asking every 3 s is cheap)
  function slots(d, r) {
    if (!r || !r.ab) return d;
    const run = r.ab.running, name = { a: 'System A', b: 'System B' };
    const rows = [['Running from', r.recovery ? 'Recovery' : name[run] || '—']];
    ['a', 'b'].forEach(x => rows.push([name[x], recSlotText(r, x).sub]));
    rows.push(['Factory firmware', r.factory ? `${r.factory} (recovery)` : 'Missing']);
    const i = d.sections.findIndex(x => x.title === 'Software');
    d.sections.splice(i < 0 ? d.sections.length : i + 1, 0, { title: 'Systems', rows });
    return d;
  }
  let built = false;
  const load = () => Promise.all([get('api/about'), get('api/recovery/state').catch(() => null)])
    .then(([d, r]) => { d = slots(d, r); if (!built) { build(d); built = true; } else update(d); }).catch(() => {});
  load();
  const t = setInterval(load, 3000);
  scr._dispose = () => clearInterval(t);
  push(scr);
}

function bars(parent, dbm) {
  const n = dbm >= -55 ? 4 : dbm >= -65 ? 3 : dbm >= -75 ? 2 : 1;
  const b = el('div', 'bars', parent);
  [10, 17, 24, 32].forEach((h, i) => el('i', i < n ? 'on' : null, b, { left: px(i * 9), height: px(h) }));
  return b;
}
function toast(scr, text, busyIcon, ms) {
  const t = el('div', 'toast', scr);
  if (busyIcon === true) el('div', 'spin', t);
  else if (busyIcon) el('div', 'ic', t, { fontSize: '64px', marginBottom: '14px' }, busyIcon);
  el('div', null, t, null, text);
  if (ms) setTimeout(() => t.remove(), ms);
  return t;
}
function wifiPage() {
  let nets = [], st = null, scanning = false, connecting = false;
  const { scr, body } = subPage('Wi-Fi', ICW.refresh, () => scan());
  const cur = el('div', 'row', body, { top: '20px', background: '#14324f' });
  const curName = T(cur, 90, 0, 30, ''), curInfo = el('div', 't', cur, { right: '30px', fontSize: '24px', opacity: .7 });
  const curIcon = el('div', 't ic', cur, { left: '28px', fontSize: '40px', color: '#4aa8ff' }, ICW.ok);
  const hint = T(body, 60, 128, 24, '', { css: { opacity: .43 } });
  const list = el('div', 'scroller-y', body); list.id = 'wlist';
  function render() {
    const on = st && st.state === 'COMPLETED' && st.ssid;
    show(cur, !!on);
    if (on) { setText(curName, st.ssid); setText(curInfo, st.ip || ''); }
    setText(hint, !st || !st.available ? 'Wi-Fi is not available' : scanning && !nets.length ? 'Searching for networks…' : 'Networks');
    list.style.top = px(on ? 170 : 160);
    list.textContent = '';
    nets.filter(n => !(on && n.ssid === st.ssid)).forEach((n, i) => {
      const r = el('div', 'row', list, { top: px(i * 108), position: 'absolute' });
      bars(r, n.signal);
      T(r, 90, 0, 30, n.ssid, { css: { maxWidth: '400px', overflow: 'hidden', textOverflow: 'ellipsis' } });
      if (n.saved) el('div', 'tag', r, null, 'Saved');
      if (n.secure) el('div', 't ic', r, { right: '28px', fontSize: '30px', opacity: .6 }, ICW.lock);
      tap(r, () => choose(n));
    });
    el('div', null, list, { position: 'absolute', top: px(nets.length * 108), height: '20px', width: '1px' });
  }
  function status() { return get('api/wifi/status').then(x => { st = x; render(); }).catch(() => {}); }
  function scan() {
    if (scanning) return;
    scanning = true; render();
    get('api/wifi/scan?go=1').then(x => { nets = x; render(); }).catch(() => {});
    setTimeout(() => get('api/wifi/scan').then(x => { nets = x; scanning = false; render(); })
      .catch(() => { scanning = false; render(); }), 4000);
  }
  function choose(n) {
    if (connecting) return;
    if (n.secure && !n.saved) return passwordPage(n, psk => connect(n, psk));
    connect(n, '');
  }
  // connect, then wait for an address; keep it only if it worked
  function connect(n, psk) {
    connecting = true;
    const top = stack[stack.length - 1];
    const t = toast(top, `Connecting to ${n.ssid}…`, true);
    get(`api/wifi/connect?ssid=${enc(n.ssid)}&psk=${enc(psk)}&sae=${n.sae ? 1 : 0}`).then(r => {
      if (!r.ok) throw new Error();
      const t0 = Date.now();
      return new Promise((ok, bad) => {
        const poll = () => get('api/wifi/status').then(x => {
          if (x.state === 'COMPLETED' && x.ssid === n.ssid && x.ip) ok(x);
          else if (Date.now() - t0 > 25000) bad(new Error());
          else setTimeout(poll, 1000);
        }, () => setTimeout(poll, 1000));
        poll();
      });
    }).then(x => get('api/wifi/save').then(() => {
      t.remove(); connecting = false; st = x;
      if (stack[stack.length - 1] !== scr) pop();
      toast(scr, `Connected to ${n.ssid}`, ICW.ok, 1800);
      scan();
    })).catch(() => {
      t.remove(); connecting = false;
      if (psk) get(`api/wifi/forget?ssid=${enc(n.ssid)}`).catch(() => {});
      toast(stack[stack.length - 1], psk ? 'Could not connect. Check the password.' : 'Could not connect.', ICW.err, 2500);
      status();
    });
  }
  // tap the connected network: offer to forget it
  tap(cur, () => {
    if (!st || !st.ssid || connecting) return;
    const ssid = st.ssid, t = toast(scr, `Forget ${ssid}?`);
    const b = el('div', null, t, { display: 'flex', gap: '20px', marginTop: '26px', justifyContent: 'center' });
    tap(el('div', 'key fn', b, { flex: '0 0 200px', height: '76px' }, 'Cancel'), () => t.remove());
    tap(el('div', 'key go', b, { flex: '0 0 200px', height: '76px', background: '#a33' }, 'Forget'), () => {
      t.remove();
      get(`api/wifi/forget?ssid=${enc(ssid)}`).finally(() => { status(); scan(); });
    });
  });
  status(); scan();
  const tm = setInterval(() => { if (!connecting) status(); }, 3000);
  const ts = setInterval(() => { if (!connecting) scan(); }, 20000);
  scr._dispose = () => { clearInterval(tm); clearInterval(ts); };
  push(scr);
}

function passwordPage(net, onConnect) {
  return textEntry({ title: net.ssid, hint: 'Password (8 characters or more)', secret: true, min: 8, max: 63,
                     go: 'Connect' }, onConnect);
}

// text entry with an on-screen keyboard (letters, two symbol layers)
// o: { title, hint, secret, min, max, go, value }
function textEntry(o, onGo) {
  const { scr, body } = subPage(o.title);
  let text = o.value || '', shift = 0, layer = o.num ? 'sym' : 'abc', visible = !o.secret;   // shift: 0 off, 1 once, 2 caps
  const field = el('div', 'field', body);
  const val = el('div', 'val', field);
  const eye = el('div', 't ic', field, { right: '26px', top: '50%', transform: 'translateY(-50%)', fontSize: '40px', opacity: .7 }, ICW.eye);
  if (o.secret) tap(eye, () => { visible = !visible; setText(eye, visible ? ICW.eyeOff : ICW.eye); draw(); });
  else show(eye, false);
  T(body, 60, 122, 24, o.hint || '', { css: { opacity: .43 } });
  const kbd = el('div', 'kbd', body);
  const L = {
    abc: [['q','w','e','r','t','y','u','i','o','p'], ['~a','a','s','d','f','g','h','j','k','l','~a'],
          ['#shift','z','x','c','v','b','n','m','#del'], ['#123', ' ', '.', '#go']],
    sym: [['1','2','3','4','5','6','7','8','9','0'], ['@','#','$','%','&','*','-','+','(',')'],
          ['#more','!','"',"'",':',';','/','?','#del'], ['#abc', ',', ' ', '.', '#go']],
    more: [['[',']','{','}','<','>','^','~','`','|'], ['\\','_','=','+','-','*','&','%','$','#'],
           ['#123','!','@','?','"',"'",':',';','#del'], ['#abc', ',', ' ', '.', '#go']],
  };
  const W = { '#shift': 1.5, '#del': 1.5, '#more': 1.5, '#123': 1.5, '#abc': 1.5, '#go': 2.6, ' ': 4.6 };
  let goKey = null;
  function draw() {
    val.textContent = visible ? text : '\u2022'.repeat(text.length);
    el('b', null, val);
    val.scrollLeft = val.scrollWidth;
    if (goKey) goKey.classList.toggle('dis', text.length < (o.min || 1));
  }
  function build() {
    kbd.textContent = '';
    for (const row of L[layer]) {
      const r = el('div', 'krow', kbd);
      for (const k of row) {
        if (k === '~a') { el('div', 'key ghost', r); continue; }
        const fn = k[0] === '#' && k.length > 1;
        const lab = k === '#shift' ? (shift === 2 ? ICW.caps : ICW.shift) : k === '#del' ? ICW.back :
                    k === '#go' ? (o.go || 'OK') : k === '#123' ? '?123' : k === '#abc' ? 'ABC' : k === '#more' ? '#+=' :
                    k === ' ' ? 'space' : (layer === 'abc' && shift ? k.toUpperCase() : k);
        const e = el('div', 'key' + (k === '#go' ? ' go' : fn || k === ' ' ? ' fn' : ''), r, { flexGrow: W[k] || 1 }, lab);
        if (k === '#shift' || k === '#del') e.classList.add('ic'), e.style.fontSize = '40px';
        if (k === '#shift' && shift) e.style.background = '#3a3a3a';
        if (k === '#go') goKey = e;
        e._k = k;
      }
    }
    draw();
  }
  function press(k) {
    if (k === '#shift') { shift = shift === 0 ? 1 : shift === 1 ? 2 : 0; return build(); }
    if (k === '#del') { text = text.slice(0, -1); return draw(); }
    if (k === '#123') { layer = 'sym'; return build(); }
    if (k === '#more') { layer = 'more'; return build(); }
    if (k === '#abc') { layer = 'abc'; return build(); }
    if (k === '#go') { if (text.length >= (o.min || 1)) onGo(text, scr); return; }
    if (text.length >= (o.max || 128)) return;
    text += layer === 'abc' && shift ? k.toUpperCase() : k;
    if (shift === 1) { shift = 0; build(); } else draw();
  }
  // keys react on touchend (no synthesized-click delay); backspace repeats while held
  let down = null, rep = 0;
  const keyAt = t => { const e = document.elementFromPoint(t.clientX, t.clientY); return e && e._k ? e : null; };
  kbd.addEventListener('touchstart', ev => {
    ev.preventDefault();
    const e = keyAt(ev.changedTouches[0]); if (!e) return;
    if (down) down.classList.remove('down');
    down = e; e.classList.add('down');
    if (e._k === '#del') { press('#del'); rep = setTimeout(function r() { press('#del'); rep = setTimeout(r, 90); }, 450); }
  }, { passive: false });
  kbd.addEventListener('touchmove', ev => {
    ev.preventDefault();
    const e = keyAt(ev.changedTouches[0]);
    if (e !== down) { clearTimeout(rep); if (down) down.classList.remove('down'); down = e; if (e) e.classList.add('down'); }
  }, { passive: false });
  kbd.addEventListener('touchend', ev => {
    ev.preventDefault(); clearTimeout(rep);
    if (!down) return;
    const k = down._k; down.classList.remove('down'); down = null;
    if (k !== '#del') press(k);
  }, { passive: false });
  build();
  push(scr);
}

// ---------- start ----------
let lastHome = -1;
// The first 3D-transformed frame after start cost ~200 ms (cube and flip stalled on their first
// frame): turn one tiny square in 3D once, black in the black corner, so that is paid at startup.
function warm3d() {
  const w = el('div', null, document.body, { position: 'fixed', left: 0, bottom: 0, width: '4px', height: '4px',
                                            background: '#000', pointerEvents: 'none' });
  w.animate([{ transform: 'perspective(1500px) rotateY(0deg)' }, { transform: 'perspective(1500px) rotateY(60deg)' }],
            { duration: 400 }).onfinish = () => w.remove();
}

function refresh() {
  return get('api/now').then(n => {
    NOW = n;
    if (!RECOVERY && lastHome >= 0 && n.home !== lastHome) onHomeKey();
    lastHome = n.home;
    if (!PAGER_BUSY) binds.forEach(fn => fn(n));
  }).catch(() => {});
}
Promise.all([get('api/meta'), get('api/now'), get('api/settings'),
             get('api/recovery/state').catch(() => ({}))]).then(([meta, now, set, rec]) => {
  META = meta; NOW = now; SET = set; lastHome = now.home;
  // booted from the recovery partition: the Recovery menu instead of the home pages
  if (rec.recovery) { buildRecovery(rec); setInterval(refresh, 1000); return; }
  buildHome();
  startOverlays();
  setTimeout(warm3d, 3000);
  pixelShift(true);
  setInterval(pixelShift, 60000);
  setInterval(refresh, 1000);
  watchEvents();
});

// the 1 s poll is fine for readings; things done by hand (charger plugged or pulled, the
// top button) come through one request airsvc holds open until they happen
function watchEvents(ev) {
  get('api/wait?ev=' + (ev || 0)).then(r => {
    if (ev && r.ev !== ev) refresh();
    watchEvents(r.ev);
  }, () => setTimeout(() => watchEvents(ev), 2000));
}
