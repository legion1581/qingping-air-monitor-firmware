'use strict';
// Weather page (second home page), its settings, and the page-cycling settings.
// Data: airsvc /api/weather (Open-Meteo, fetched every 30 min). Effects (rain, snow, fog,
// clouds, stars, lightning) are CSS animations of transform/opacity only (compositor), built
// once per condition and shown only while the page is on screen.

const WX = { d: null, page: null, vis: false, fx: '', draw: null, timer: 0 };
const wxReady = () => !!(WX.d && WX.d.data && WX.d.data.daily);

// WMO weather code -> [text, kind]
function wmo(c) {
  if (c === 0) return ['Clear', 'clear'];
  if (c === 1) return ['Mostly clear', 'clear'];
  if (c === 2) return ['Partly cloudy', 'partly'];
  if (c === 3) return ['Cloudy', 'cloud'];
  if (c === 45 || c === 48) return ['Fog', 'fog'];
  if (c >= 51 && c <= 55) return ['Drizzle', 'drizzle'];
  if (c === 56 || c === 57) return ['Freezing drizzle', 'sleet'];
  if (c === 61) return ['Light rain', 'rain'];
  if (c === 63) return ['Rain', 'rain'];
  if (c === 65) return ['Heavy rain', 'heavy'];
  if (c === 66 || c === 67) return ['Freezing rain', 'sleet'];
  if (c === 71) return ['Light snow', 'snow'];
  if (c === 73) return ['Snow', 'snow'];
  if (c === 75) return ['Heavy snow', 'snow'];
  if (c === 77) return ['Snow grains', 'snow'];
  if (c === 80 || c === 81) return ['Rain showers', 'rain'];
  if (c === 82) return ['Heavy showers', 'heavy'];
  if (c === 85 || c === 86) return ['Snow showers', 'snow'];
  if (c === 95) return ['Thunderstorm', 'storm'];
  if (c === 96 || c === 99) return ['Thunderstorm with hail', 'storm'];
  return ['', 'cloud'];
}

// ---------- icons (SVG, 64x64) ----------
const IW = {
  sun: '<g stroke="#ffd23f" stroke-width="4" stroke-linecap="round">' +
       [0, 45, 90, 135, 180, 225, 270, 315].map(a => {
         const r = a * Math.PI / 180, c = Math.cos(r), s = Math.sin(r);
         return `<line x1="${(32 + c * 18).toFixed(1)}" y1="${(32 + s * 18).toFixed(1)}" x2="${(32 + c * 25).toFixed(1)}" y2="${(32 + s * 25).toFixed(1)}"/>`;
       }).join('') + '</g><circle cx="32" cy="32" r="12" fill="#ffd23f"/>',
  moon: '<path d="M40 10a22 22 0 1 0 14 34A18 18 0 0 1 40 10z" fill="#f2eecb"/>',
  cloud: c => `<g fill="${c || '#eef3f8'}"><circle cx="24" cy="34" r="10"/><circle cx="36" cy="28" r="13"/>` +
              '<circle cx="46" cy="36" r="8"/><rect x="14" y="34" width="40" height="10" rx="5"/></g>',
};
function wxIcon(kind, night, size) {
  const sz = size || 44;
  const body = (() => {
    const up = c => `<g transform="translate(0,-7)">${IW.cloud(c)}</g>`;
    const lines = (n, col) => Array.from({ length: n }, (_, i) => {
      const x = 22 + i * (22 / Math.max(1, n - 1));
      return `<line x1="${x}" y1="45" x2="${x - 4}" y2="57" stroke="${col}" stroke-width="3.5" stroke-linecap="round"/>`;
    }).join('');
    const flakes = n => Array.from({ length: n }, (_, i) => `<circle cx="${22 + i * 10}" cy="${i % 2 ? 56 : 49}" r="3" fill="#fff"/>`).join('');
    switch (kind) {
      case 'clear': return night ? IW.moon : IW.sun;
      case 'partly': return `<g transform="translate(-6,-8) scale(.8)">${night ? IW.moon : IW.sun}</g><g transform="translate(4,6)">${IW.cloud()}</g>`;
      case 'cloud': return `<g transform="translate(-6,-4) scale(.8)" opacity=".7">${IW.cloud('#b9c4cf')}</g><g transform="translate(3,4)">${IW.cloud()}</g>`;
      case 'fog': return up('#cfd6dd') + '<g stroke="#cfd6dd" stroke-width="3.5" stroke-linecap="round"><line x1="12" y1="47" x2="52" y2="47"/><line x1="16" y1="55" x2="46" y2="55"/></g>';
      case 'drizzle': return up() + [24, 34, 44].map((x, i) => `<circle cx="${x}" cy="${i % 2 ? 55 : 49}" r="2.6" fill="#5ac8fa"/>`).join('');
      case 'rain': return up() + lines(3, '#5ac8fa');
      case 'heavy': return up('#c9d2dc') + lines(4, '#5ac8fa');
      case 'sleet': return up() + lines(2, '#5ac8fa') + '<circle cx="44" cy="53" r="3" fill="#fff"/>';
      case 'snow': return up() + flakes(3);
      case 'storm': return up('#aeb8c3') + '<polygon points="35,38 25,53 32,53 28,64 42,47 35,47 39,38" fill="#ffd23f"/>' + lines(2, '#5ac8fa').replace(/x1="22"/, 'x1="18"');
      default: return IW.cloud();
    }
  })();
  return `<svg width="${sz}" height="${sz}" viewBox="0 0 64 64">${body}</svg>`;
}

// ---------- helpers ----------
const wxT = c => SET && SET.temp_unit === 'F' ? c * 9 / 5 + 32 : c;
const wxDeg = c => c === null || c === undefined || isNaN(c) ? '–' : Math.round(wxT(c)).toString().replace('-', '−') + '°';
function tCol(c) {                       // temperature colour, °C
  const st = [[-20, [122, 108, 255]], [-10, [79, 141, 255]], [0, [60, 200, 240]], [10, [95, 211, 138]],
              [18, [200, 216, 74]], [25, [255, 179, 64]], [32, [255, 106, 61]]];
  if (c <= st[0][0]) return `rgb(${st[0][1]})`;
  for (let i = 1; i < st.length; i++) {
    if (c <= st[i][0]) {
      const [a, ca] = st[i - 1], [b, cb] = st[i], u = (c - a) / (b - a);
      return `rgb(${ca.map((v, j) => Math.round(v + (cb[j] - v) * u)).join(',')})`;
    }
  }
  return `rgb(${st[st.length - 1][1]})`;
}
// "2026-12-15T08:57" -> ms in the location's local frame (read with getUTC*)
const wxMs = s => Date.parse(s + (s.length === 10 ? 'T00:00Z' : 'Z'));
function wxHm(s) {
  const h = +s.slice(11, 13), m = s.slice(14, 16);
  if (use24()) return `${String(h).padStart(2, '0')}:${m}`;
  return `${h % 12 || 12}:${m} ${h < 12 ? 'AM' : 'PM'}`;
}
const BG = {
  clear: ['#1f63c4', '#5a9ee8'], partly: ['#3a6aa6', '#7aa4d2'], cloud: ['#4d6178', '#7d8fa3'],
  fog: ['#62696f', '#90979e'], drizzle: ['#45576a', '#6e7f90'], rain: ['#38485a', '#5b6b7b'],
  heavy: ['#2c3846', '#4a5868'], sleet: ['#4a5a6c', '#77889a'], snow: ['#62758c', '#9db0c3'],
  storm: ['#262a38', '#474c61'],
};
const BGN = {
  clear: ['#060d24', '#1b2a52'], partly: ['#0e1830', '#26365a'], cloud: ['#161d28', '#2c3644'],
  fog: ['#22262b', '#3d4248'], drizzle: ['#121a24', '#29333f'], rain: ['#0f151c', '#252f3a'],
  heavy: ['#0b1016', '#1f2832'], sleet: ['#161e2a', '#303c4c'], snow: ['#1a2231', '#364154'],
  storm: ['#0c0d14', '#24273a'],
};

// ---------- the page ----------
function buildWeather() {
  const page = el('div', 'page wx');
  const bg = el('div', 'wxbg', page);
  // effects: a layer of their own above the pager (app.js puts it there), not inside the page, so
  // a swipe never moves them (moving them makes every effect layer repaint); they fade instead
  const fx = el('div', 'wxfx');
  fx.style.display = 'none';                  // effects run only while the page is on screen (wxVisible)
  const body = el('div', 'abs', page, { inset: 0 });

  // nothing set / loading
  const empty = el('div', 'wxempty', page);
  const eIc = el('div', null, empty);
  const eTx = el('div', 'et', empty);
  const eBt = button(empty, 'Choose location', 'blue', () => wxSettingsPage());

  // current conditions
  const city = el('div', 't wxcity', body);
  const temp = el('div', 't wxtemp', body);
  const cond = el('div', 't wxcond', body);
  const hl = el('div', 't wxhl', body);

  // sunrise / sunset card
  const sun = el('div', 'wxcard wxsun', body);
  const sHd = el('div', 'hd', sun);
  const arc = el('div', 'arc', sun);
  const sTimes = el('div', 'st', sun);
  const sUp = el('span', null, sTimes), sDn = el('span', null, sTimes);
  const sDay = el('div', 'sd', sun);

  // 7-day card
  const wk = el('div', 'wxcard wxweek', body);
  const wHd = el('div', 'hd', wk);
  el('span', null, wHd, null, '7-DAY FORECAST');
  const upd = el('span', 'upd', wHd);
  const rows = Array.from({ length: 7 }, () => {
    const r = el('div', 'wr', wk);
    const day = el('div', 'dn', r), ic = el('div', 'di', r), pp = el('div', 'pp', r);
    const lo = el('div', 'lo', r), bar = el('div', 'bar', r), seg = el('b', null, bar), dot = el('i', null, bar);
    const hi = el('div', 'hi', r);
    return { r, day, ic, pp, lo, seg, dot, hi, key: '' };
  });

  let lastKind = '', lastMin = -1;
  function draw(force) {
    const W = WX.d;
    const ok = wxReady();
    show(empty, !ok); show(body, ok); show(fx, ok);
    if (!ok) {
      bg.style.background = 'linear-gradient(#10192a, #22324c)';
      eIc.innerHTML = wxIcon('partly', false, 120);
      setText(eTx, !W || !W.set ? 'Choose a location to see the weather' : W.busy || W.age < 0 ? 'Getting the forecast…' : 'No forecast: check the Wi-Fi');
      show(eBt, !W || !W.set);
      wxFx('');
      return;
    }
    const d = W.data, c = d.current, dl = d.daily;
    const nowMs = Date.now() + d.utc_offset_seconds * 1000;
    const minute = Math.floor(nowMs / 60000);
    const [txt, kind] = wmo(c.weather_code);
    const night = !c.is_day;
    if (kind + night !== lastKind) {
      lastKind = kind + night;
      const g = (night ? BGN : BG)[kind] || BG.cloud;
      bg.style.background = `linear-gradient(180deg, ${g[0]} 0%, ${g[1]} 100%)`;
    }
    wxFx(on1('wx_fx') ? kind + (night ? '-n' : '') : '');
    if (!force && minute === lastMin) return;
    lastMin = minute;

    city.innerHTML = `<span class="ic">\ue0c8</span>`; city.appendChild(document.createTextNode(W.name || 'Here'));
    city.classList.toggle('ell', (W.name || '').length > 18);
    setText(temp, wxDeg(c.temperature_2m));
    setText(cond, txt);
    setText(hl, `H:${wxDeg(dl.temperature_2m_max[0])}  L:${wxDeg(dl.temperature_2m_min[0])}  ·  Feels ${wxDeg(c.apparent_temperature)}`);

    // sun: today's arc; after sunset the next sunrise
    const sr = dl.sunrise[0], ss = dl.sunset[0];
    const tr = wxMs(sr), ts = wxMs(ss);
    const f = (nowMs - tr) / (ts - tr);
    const up = f >= 0 && f <= 1;
    sHd.innerHTML = `<span class="ic">\ue1c6</span>${up ? 'SUNSET' : 'SUNRISE'}<span class="nx"></span>`;
    const next = nowMs < tr ? sr : up ? ss : (dl.sunrise[1] || sr);
    const mins = Math.round((ts - tr) / 60000);
    setText(sDay, `Daylight ${Math.floor(mins / 60)} h ${String(mins % 60).padStart(2, '0')} min`);
    sUp.innerHTML = `<b class="ic">\ue5d8</b>${wxHm(sr)}`;
    sDn.innerHTML = `<b class="ic">\ue5db</b>${wxHm(ss)}`;
    sHd.lastChild.textContent = wxHm(next);
    // arc: half ellipse 250x86, horizon at y 92
    const W2 = 250, H2 = 80, y0 = 92, cx = W2 / 2 + 10;
    const fx2 = Math.max(0, Math.min(1, f));
    const px2 = cx - Math.cos(fx2 * Math.PI) * W2 / 2, py2 = y0 - Math.sin(fx2 * Math.PI) * H2;
    const path = `M${cx - W2 / 2} ${y0} A${W2 / 2} ${H2} 0 0 1 ${cx + W2 / 2} ${y0}`;
    arc.innerHTML = `<svg width="270" height="104" viewBox="0 0 270 104">` +
      `<defs><linearGradient id="wxsg" x1="0" x2="0" y1="0" y2="1"><stop offset="0" stop-color="#ffe082" stop-opacity=".45"/>` +
      `<stop offset="1" stop-color="#ffe082" stop-opacity="0"/></linearGradient>` +
      `<clipPath id="wxsc"><rect x="0" y="0" width="${up ? px2 : f > 1 ? 270 : 0}" height="${y0}"/></clipPath></defs>` +
      `<path d="${path} Z" fill="url(#wxsg)" clip-path="url(#wxsc)"/>` +
      `<path d="${path}" fill="none" stroke="rgba(255,255,255,.35)" stroke-width="2.5" stroke-dasharray="5 6"/>` +
      `<path d="${path}" fill="none" stroke="#ffd54f" stroke-width="3" clip-path="url(#wxsc)"/>` +
      `<line x1="0" y1="${y0}" x2="270" y2="${y0}" stroke="rgba(255,255,255,.4)" stroke-width="1.5"/>` +
      (up ? `<circle cx="${px2.toFixed(1)}" cy="${py2.toFixed(1)}" r="11" fill="#ffd54f" opacity=".35"/>` +
            `<circle cx="${px2.toFixed(1)}" cy="${py2.toFixed(1)}" r="7" fill="#fff4c2"/>` : '') +
      `</svg>`;

    // week: bars on a common scale
    let mn = Infinity, mx = -Infinity;
    for (let i = 0; i < 7; i++) { mn = Math.min(mn, dl.temperature_2m_min[i]); mx = Math.max(mx, dl.temperature_2m_max[i]); }
    const span = Math.max(1, mx - mn);
    rows.forEach((w, i) => {
      if (dl.time[i] === undefined) { show(w.r, false); return; }
      show(w.r, true);
      const lo = dl.temperature_2m_min[i], hi = dl.temperature_2m_max[i], code = dl.weather_code[i];
      const pp = dl.precipitation_probability_max ? dl.precipitation_probability_max[i] : null;
      const day = i ? DAY3[new Date(wxMs(dl.time[i])).getUTCDay()] : 'Today';
      const k = [day, lo, hi, code, pp, i ? '' : c.temperature_2m, SET.temp_unit].join('|');
      if (k === w.key) return;
      w.key = k;
      setText(w.day, day);
      w.ic.innerHTML = wxIcon(wmo(code)[1], false, 46);
      setText(w.pp, pp !== null && pp >= 20 ? `${Math.round(pp / 10) * 10}%` : '');
      setText(w.lo, wxDeg(lo)); setText(w.hi, wxDeg(hi));
      const a = (lo - mn) / span * 100, b = (hi - mn) / span * 100;
      Object.assign(w.seg.style, { marginLeft: a + '%', width: Math.max(4, b - a) + '%',
                                   background: `linear-gradient(90deg, ${tCol(lo)}, ${tCol(hi)})` });
      show(w.dot, i === 0);
      if (i === 0) w.dot.style.marginLeft = `calc(${Math.max(0, Math.min(100, (c.temperature_2m - mn) / span * 100))}% - 6px)`;
    });
    const age = Math.max(0, W.age);
    const t = new Date(Date.now() - age * 1000 + (NOW && NOW.tzoff ? NOW.tzoff * 1000 : 0));
    setText(upd, `Updated ${hm(t, false)}`);
  }
  WX.page = page;
  WX.draw = draw;
  WX.fxEl = fx;
  clocks.push(() => { if (WX.vis) draw(false); });
  setHooks.push(() => { lastMin = -1; rows.forEach(w => { w.key = ''; }); if (WX.vis) draw(true); });
  pageShown.push(name => { if (name === 'weather') wxLoad(); });
  draw(true);
  wxLoad();
  WX.timer = setInterval(() => wxLoad(), 5 * 60000);
  return page;
}
function wxLoad() {
  return get('api/weather').then(w => {
    WX.d = w;
    if (WX.draw) WX.draw(true);
    clearTimeout(WX.retry);
    if (w.set && (!w.data || w.busy)) WX.retry = setTimeout(wxLoad, 3000);   // waiting for the first fetch
    return w;
  }).catch(() => {});
}
// the page is (partly) on screen: run its effects; off screen: drop them
function wxVisible(on) {
  on = on && !WX.hold;
  if (WX.vis === on) return;
  WX.vis = on; WX.dim = false;
  const f = WX.fxEl;
  if (f) {
    f.style.display = on ? '' : 'none';
    // fade in two frames later, unless a swipe away (wxDim), a page transition (wxHold) or a hide
    // came first: passing quickly through the weather page used to start the fade-in mid-swipe,
    // so the rain showed over the next page until the swipe ended
    if (on) {
      f.style.transition = 'none'; f.style.opacity = '0';
      const tok = WX.tok = (WX.tok || 0) + 1;
      afterPaint(() => {
        if (tok !== WX.tok || !WX.vis || WX.dim || WX.hold) return;
        f.style.transition = 'opacity 900ms ease'; f.style.opacity = '0.999';
      });
    }
  }
  if (on && WX.draw) WX.draw(false);
}
// swipe away from the weather page: hide the effects (an opacity-0 layer is not drawn)
function wxDim(on) {
  const f = WX.fxEl;
  if (!f || !WX.vis || !!WX.dim === on) return;
  WX.dim = on;
  f.style.transition = on ? 'none' : 'opacity 600ms ease';   // off at once: effects + moving pages overload the GPU
  f.style.opacity = on ? '0' : '0.999';
}
// page transition: fade the effects out and keep them off until it is over
function wxHold(on) {
  WX.hold = on;
  const f = WX.fxEl;
  if (on && WX.vis && f) {
    f.style.transition = 'opacity 280ms ease'; f.style.opacity = '0';
    setTimeout(() => { if (WX.hold) wxVisible(false); }, 300);
  } else if (on) wxVisible(false);
}

// ---------- effects ----------
function wxFx(kind) {
  if (kind === WX.fx || !WX.fxEl) return;
  WX.fx = kind;
  const f = WX.fxEl;
  f.innerHTML = '';
  if (!kind) return;
  const [k, n] = kind.split('-');
  const night = n === 'n';
  const R = Math.random;
  const rain = (count, light) => {
    for (let i = 0; i < count; i++) {
      const z = R(), dur = light ? 1.1 + z * 0.6 : 0.5 + z * 0.35;
      const h = light ? 14 + z * 12 : 28 + z * 34;
      el('i', 'rn', f, { left: px(R() * 820), height: px(h), opacity: ((light ? .25 : .35) + z * .4).toFixed(2),
                         animationDuration: dur.toFixed(2) + 's', animationDelay: (-R() * dur).toFixed(2) + 's' });
    }
  };
  const snow = count => {
    for (let i = 0; i < count; i++) {
      const z = R(), size = 3 + z * 7, dur = 18 - z * 9;
      const s = el('i', 'sn', f, { left: px(R() * 720), width: px(size), height: px(size), opacity: (.45 + z * .5).toFixed(2),
                                   animationDuration: dur.toFixed(1) + 's', animationDelay: (-R() * dur).toFixed(1) + 's' });
      s.style.setProperty('--sx', px(Math.round(10 + R() * 30)));
    }
  };
  const clouds = (count, alpha) => {
    for (let i = 0; i < count; i++) {
      const dur = 70 + R() * 50, w = 380 + R() * 260;
      el('i', 'cl', f, { top: px(60 + R() * 420), width: px(w), height: px(w * 0.42),
                         opacity: (alpha * (0.6 + R() * 0.4)).toFixed(2),
                         animationDuration: dur.toFixed(0) + 's', animationDelay: (-R() * dur).toFixed(0) + 's' });
    }
  };
  if (k === 'clear' && night) {
    // stars only in open sky: the layer is above the page, and a star on a card or on the
    // text looks like a speck left on the screen
    const P = WX.page.getBoundingClientRect();
    // (the cards have a fixed size; the text may not be filled in yet, so its whole block is kept clear)
    const avoid = [...WX.page.querySelectorAll('.wxcard')].map(e => {
      const r = e.getBoundingClientRect();
      return [r.left - P.left - 8, r.top - P.top - 8, r.right - P.left + 8, r.bottom - P.top + 8];
    }).filter(r => r[2] > r[0] && r[3] > r[1]);
    avoid.push([0, 0, 720, 60], [20, 70, 395, 312]);   // status bar; place, temperature, condition
    const free = (x, y) => !avoid.some(r => x > r[0] && x < r[2] && y > r[1] && y < r[3]);
    for (let i = 0, tries = 0; i < 36 && tries < 600; tries++) {
      const x = R() * 716, y = R() * 716;
      if (!free(x, y)) continue;
      i++;
      const s = 1.5 + R() * 2.5, dur = 2.5 + R() * 4;
      el('i', 'star', f, { left: px(x), top: px(y), width: px(s), height: px(s),
                         animationDuration: dur.toFixed(1) + 's', animationDelay: (-R() * dur).toFixed(1) + 's' });
    }
  } else if (k === 'clear') el('i', 'glow', f);
  else if (k === 'partly') { if (!night) el('i', 'glow', f); clouds(3, .5); }
  else if (k === 'cloud') clouds(5, .7);
  else if (k === 'fog') for (let i = 0; i < 4; i++) {
    const dur = 40 + R() * 40;
    el('i', 'fg', f, { top: px(80 + i * 150 + R() * 40), opacity: (.5 + R() * .4).toFixed(2),
                       animationDuration: dur.toFixed(0) + 's', animationDelay: (-R() * dur).toFixed(0) + 's' });
  }
  else if (k === 'drizzle') rain(32, true);
  else if (k === 'rain') rain(55);
  else if (k === 'heavy') rain(80);
  else if (k === 'sleet') { rain(30); snow(18); }
  else if (k === 'snow') snow(40);
  else if (k === 'storm') { rain(65); el('i', 'fl', f); }
}

// ---------- settings: Weather ----------
function wxSettingsPage() {
  const base = stack.length;               // this page's index in the stack once pushed
  const { scr, flow } = sPage('Weather');
  const c = secCard(flow);
  c.style.marginTop = '10px';
  const loc = sRow(c, { label: 'Location', value: '', chev: 1, onTap: () => wxLocationPage(base) });
  swKey(c, { label: 'Weather effects', sub: 'Rain, snow, fog, clouds and stars on the weather page' }, 'wx_fx',
        () => { if (WX.draw) WX.draw(true); });
  const c2 = secCard(flow, 'Forecast');
  const st = sRow(c2, { label: 'Updated', value: '' });
  sRow(c2, { label: 'Source', value: 'Open-Meteo' });
  button(flow, 'Refresh now', '', () => get('api/weather/refresh').then(() => { toast(scr, 'Refreshing…', true, 1500);
    setTimeout(() => wxLoad().then(draw), 2500); }));
  note(flow, 'The forecast is fetched every 30 minutes. Temperatures follow Settings > Units.');
  function draw() {
    loc.set(SET.wx_name || (SET.wx_lat ? `${SET.wx_lat}, ${SET.wx_lon}` : 'Not set'));
    const W = WX.d;
    st.set(!W || !W.set ? '–' : W.busy ? 'Updating…' : W.age < 0 ? 'Not yet' :
           W.age < 90 ? 'Just now' : W.age < 3600 ? `${Math.round(W.age / 60)} min ago` : `${Math.round(W.age / 3600)} h ago`);
  }
  draw();
  setHooks.push(draw);
  const t = setInterval(() => wxLoad().then(draw), 4000);
  scr._dispose = () => { clearInterval(t); const i = setHooks.indexOf(draw); if (i >= 0) setHooks.splice(i, 1); };
  push(scr);
}
function wxSetLoc(lat, lon, name, base) {
  return get(`api/weather/set?lat=${lat}&lon=${lon}&name=${enc(name)}`).then(() =>
    get('api/settings')).then(s => { SET = s; setHooks.forEach(fn => fn()); wxLoad(); popTo(base); });
}
function wxLocationPage(base) {
  const { scr, flow } = sPage('Location');
  const c = secCard(flow);
  c.style.marginTop = '10px';
  sRow(c, { icon: '\ue8b6', color: COL.blue, label: 'Search for a city', chev: 1, onTap: () => wxSearch(base) });
  const signed = !!(HA.st && HA.st.signed);
  sRow(c, { icon: SI.home, color: COL.ha, label: 'Use Home Assistant location',
    sub: signed ? 'The home location set in Home Assistant' : 'Sign in to Home Assistant first', chev: 1, onTap: a => {
      if (!signed) return;
      toast(scr, 'Asking Home Assistant…', true, 8000);
      get('api/weather/ha').then(r => {
        if (!r.ok) { toast(scr, r.err || 'Failed', ICW.err, 2500); return; }
        wxSetLoc(r.lat, r.lon, r.name, base);
      }).catch(() => toast(scr, 'Failed', ICW.err, 2500));
    } }).r.classList.toggle('dim', !signed);
  if (SET.wx_lat) button(flow, 'Remove location', 'red', () =>
    confirmBox('Remove location?', 'The weather page shows nothing until you choose a location again.', 'Remove', true,
      () => wxSetLoc('', '', '', base)));
  push(scr);
}
function wxSearch(base) {
  textEntry({ title: 'Search for a city', hint: 'City name, for example Moscow', value: '', min: 2, max: 60, go: 'Search' },
    (text, scr) => {
      toast(scr, 'Searching…', true, 20000);
      get('api/weather/geo?q=' + enc(text)).then(() => {
        let n = 0;
        const poll = () => get('api/weather/georesult').then(r => {
          if (r && r.busy && ++n < 40) { setTimeout(poll, 500); return; }
          const res = r && r.results ? r.results : null;
          if (!res) { toast(scr, r === null ? 'Search failed: check the Wi-Fi' : 'Nothing found', ICW.err, 2500); return; }
          scr.querySelectorAll('.toast').forEach(t => t.remove());
          wxResults(res, base);
        });
        poll();
      });
    });
}
function wxResults(res, base) {
  const { scr, flow } = sPage('Choose a place');
  const c = secCard(flow);
  c.style.marginTop = '10px';
  res.forEach(p => {
    const where = [p.admin1, p.country].filter(Boolean).join(', ');
    sRow(c, { label: p.name, sub: where, chev: 1, onTap: () => wxSetLoc(p.latitude, p.longitude, p.name, base) });
  });
  note(flow, 'Places from Open-Meteo\'s geocoding (GeoNames).');
  push(scr);
}

// ---------- settings: page cycling ----------
const CRUISE_EVERY = [['10', '10 seconds'], ['15', '15 seconds'], ['30', '30 seconds'], ['60', '1 minute'],
                      ['120', '2 minutes'], ['300', '5 minutes']];
const CRUISE_FX = [['fade', 'Fade', 'A slow, smooth cross-fade'], ['slide', 'Slide', 'Glides across like a swipe'],
                   ['rise', 'Rise', 'The new page rises over the old one'],
                   ['zoom', 'Zoom', 'Zooms out of one page into the other'],
                   ['cube', 'Cube', 'Turns like the sides of a cube'], ['flip', 'Flip', 'Flips over like a card'],
                   ['random', 'Random', 'A different one every time'], ['none', 'None', 'Switches at once']];
const cruiseLabel = () => (CRUISE_EVERY.find(x => x[0] === SET.cruise_s) || [0, SET.cruise_s + ' s'])[1];
function cruisePage() {
  const { scr, flow } = sPage('Page cycling');
  const c = secCard(flow);
  c.style.marginTop = '10px';
  swKey(c, { label: 'Cycle Air and Weather', sub: 'Switches between the two pages on its own' }, 'cruise');
  const ev = sRow(c, { label: 'Switch every', value: '', chev: 1, onTap: () => choicePage('Switch every', CRUISE_EVERY,
    SET.cruise_s, v => setSet('cruise_s', v)) });
  const tr = sRow(c, { label: 'Transition', value: '', chev: 1, onTap: () => choicePage('Transition', CRUISE_FX,
    SET.cruise_fx, v => setSet('cruise_fx', v)) });
  button(flow, 'Try the transition', 'blue', () => PAGER_CYCLE(SET.cruise_fx || 'fade'));
  note(flow, 'Cycling pauses while you use the Panel and starts again when it has been left alone for a while ' +
             '(at least 30 seconds). It needs a weather location.');
  const draw = () => {
    ev.set(cruiseLabel());
    tr.set((CRUISE_FX.find(x => x[0] === SET.cruise_fx) || CRUISE_FX[0])[1]);
  };
  draw();
  setHooks.push(draw);
  scr._dispose = () => { const i = setHooks.indexOf(draw); if (i >= 0) setHooks.splice(i, 1); };
  push(scr);
}
