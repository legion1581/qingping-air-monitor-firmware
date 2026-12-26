'use strict';
// Settings hub (third home page), its sub-pages, the Home Assistant page (second home page),
// and the screen saver. Loaded before app.js; everything here
// runs only after app.js has started (helpers el/T/tap/push/pop/subPage/textEntry live there).

let SET = null;                 // /api/settings (strings; '1'/'0' for switches)
let HOME_PAGE = 'air';          // home pager page on screen: air | weather | settings
let goHomePage = () => {};      // set by buildHome
const pageShown = [];           // fn(name) on every home page change
const setHooks = [];            // fn() after every settings change

const SI = {
  wifi: '', bt: '', btc: '', bts: '', home: '', mqtt: '', bright: '',
  vol: '', notif: '', moon: '', units: '', grade: '', tune: '',
  build: '', time: '', label: '', code: '', reset: '', info: '',
  gift: '', snow: '', refresh: '', add: '', remove: '', usb: '',
  power: '', warn: '', headset: '', speaker: '', keyboard: '', mouse: '',
  devices: '', play: '', sync: '', auto: '', tv: '', watch: '',
  phone: '', laptop: '', check: '',
};
const COL = { blue: '#2f8cff', ha: '#18a0d8', mqtt: '#7e57c2', disp: '#f0a020', sound: '#ff5a5f',
              air: '#1fa38f', sys: '#5c5c66', bonus: '#e0407a' };

function setSet(k, v) {
  return get(`api/settings/set?k=${enc(k)}&v=${enc(String(v))}`).then(s => {
    SET = s; setHooks.forEach(fn => fn()); return s;
  });
}
const on1 = k => SET && SET[k] === '1';

// ---------- building blocks ----------
function secCard(flow, title) {
  if (title) el('div', 'sec', flow, null, title);
  return el('div', 'card2', flow);
}
// one settings row: { icon, color, label, sub, value, chev, onTap, sw(on) }
function sRow(card, o) {
  const r = el('div', 'r2', card);
  if (o.icon) el('div', 'ico', r, { background: o.color || '#333' }, o.icon);
  const lab = el('div', 'lab', r, null, o.label);
  if (String(o.label || '').length > 22) lab.classList.add('ell');
  const sub = o.sub !== undefined ? el('small', null, lab, null, o.sub) : null;
  const val = o.value !== undefined ? el('div', 'val', r, null, o.value) : null;
  const vEll = v => val.classList.toggle('ell', String(v).length > 18);
  if (val) vEll(o.value);
  let sw = null;
  if (o.sw) { sw = el('div', 'sw', r); el('i', null, sw); }
  if (o.right) r.appendChild(o.right);
  if (o.chev) el('div', 'chev', r, null, ICW.chev);
  const a = {
    r, lab, val, sw,
    set(v) { if (val) { setText(val, v); vEll(v); } },
    setSub(v) { if (sub) setText(sub, v); },
    on(b) { if (sw) sw.classList.toggle('on', !!b); },
  };
  if (o.sw) tap(r, () => { const nv = !sw.classList.contains('on'); a.on(nv); o.sw(nv); });
  else if (o.onTap) tap(r, () => o.onTap(a));
  return a;
}
// a switch bound to a '1'/'0' setting
function swKey(card, o, key, after) {
  const a = sRow(card, Object.assign({}, o, { sw: v => setSet(key, v ? '1' : '0').then(() => after && after(v)) }));
  a.on(on1(key));
  return a;
}
function sPage(title, rightIcon, onRight) {
  const { scr, body } = subPage(title, rightIcon, onRight);
  const sc = el('div', 'abs scroller-y', body, { left: 0, top: 0, width: '720px', height: '620px' });
  const flow = el('div', 'flow', sc);
  return { scr, body, flow };
}
function button(parent, label, cls, fn) { return tap(el('div', 'bt' + (cls ? ' ' + cls : ''), parent, null, label), fn); }
function note(parent, text) { return el('div', 'note', parent, null, text); }

// slider 0..100; onChange(v, final) is throttled while dragging and always sent on release
function slider(parent, icon, v0, onChange) {
  const s = el('div', 'sl', parent);
  el('div', 'ic', s, null, icon);
  const trk = el('div', 'trk', s), fill = el('b', null, trk), pct = el('div', 'pct', trk);
  let v = v0, rect = null, last = 0, held = false;
  const draw = () => { fill.style.width = v + '%'; setText(pct, Math.round(v) + '%'); };
  const at = x => Math.max(0, Math.min(100, (x - rect.left) / rect.width * 100));
  const send = fin => { const t = performance.now(); if (fin || t - last > 150) { last = t; onChange(Math.round(v), fin); } };
  trk.addEventListener('touchstart', e => {
    e.stopPropagation(); held = true; rect = trk.getBoundingClientRect(); v = at(e.touches[0].clientX); draw(); send(false);
  }, { passive: true });
  trk.addEventListener('touchmove', e => {
    e.stopPropagation(); e.preventDefault(); v = at(e.touches[0].clientX); draw(); send(false);
  }, { passive: false });
  const end = e => { e.stopPropagation(); held = false; send(true); };
  trk.addEventListener('touchend', end, { passive: true });
  trk.addEventListener('touchcancel', end, { passive: true });
  draw();
  return { s, set(nv) { if (!held && Math.round(nv) !== Math.round(v)) { v = nv; draw(); } } };
}

// - value + ; o: { get, set, min, max, step, fmt, off }   (off: below min = "Off", null)
function stepper(o) {
  const w = el('div', 'stp');
  const minus = el('div', 'b', w, null, SI.remove), v = el('div', 'v', w), plus = el('div', 'b', w, null, SI.add);
  let cur = o.get(), t = 0;
  const draw = () => setText(v, cur === null ? 'Off' : o.fmt(cur));
  const bump = d => {
    let n;
    if (cur === null) n = d > 0 ? o.min : null;
    else {
      n = +(Math.round((cur + d * o.step) / o.step) * o.step).toFixed(2);
      if (n < o.min) n = o.off ? null : o.min;
      if (n > o.max) n = o.max;
    }
    cur = n; draw();
    clearTimeout(t); t = setTimeout(() => o.set(cur), 500);
  };
  tap(minus, () => bump(-1)); tap(plus, () => bump(1));
  draw();
  return w;
}

function confirmBox(title, body, okLabel, danger, onOk) {
  const host = stack[stack.length - 1];
  const m = el('div', 'modal', host), b = el('div', 'box', m);
  el('div', 'mt', b, null, title);
  if (body) el('div', 'mb', b, null, body);
  const a = el('div', 'ma', b);
  button(a, 'Cancel', '', () => m.remove());
  button(a, okLabel, danger ? 'red' : 'blue', () => { m.remove(); onOk(); });
  tap(m, () => {});
}

// single choice list; opts: [[value, label, sub]]
function choicePage(title, opts, cur, onPick, text) {
  const { scr, flow } = sPage(title);
  const card = secCard(flow);
  card.style.marginTop = '10px';
  const rows = opts.map(([v, l, s]) => {
    const a = sRow(card, { label: l, sub: s, onTap: () => pick(v) });
    a.ck = el('div', 'ic', a.r, { fontSize: '38px', color: COL.blue }, SI.check);
    a.v = v;
    return a;
  });
  const mark = c => rows.forEach(a => show(a.ck, a.v === c));
  function pick(v) { mark(v); onPick(v); setTimeout(pop, 200); }
  mark(cur);
  if (text) note(flow, text);
  push(scr);
}

// close every sub-page above the one at index `depth` (0 = home), animating only the last
function popTo(depth) {
  while (stack.length > depth + 2) { const t = stack.splice(stack.length - 2, 1)[0]; t.remove(); if (t._dispose) t._dispose(); }
  if (stack.length > depth + 1) pop();
}
function editText(title, hint, key, o) {
  o = o || {};
  textEntry({ title, hint, value: SET[key] === '********' ? '' : SET[key], secret: !!o.secret, min: o.min || 0,
              max: o.max || 120, go: 'Save' }, (text, scr) => {
    if (o.check && !o.check(text)) { toast(scr, o.bad || 'Not valid', ICW.err, 2200); return; }
    setSet(key, text).then(() => pop());
  });
}

// ---------- home page 3: the settings hub ----------
const HUB = {};
function buildSettings() {
  const page = el('div', 'page');
  const sc = el('div', 'abs scroller-y', page, { left: 0, top: '72px', width: '720px', height: '648px' });
  const flow = el('div', 'flow', sc);
  el('div', null, flow, { fontSize: '44px', fontWeight: 500, margin: '12px 0 18px 8px' }, 'Settings');

  // quick controls
  const qc = el('div', 'qc', flow);
  const br = slider(qc, SI.bright, NOW ? NOW.brightness : 60, v => {
    get('api/brightness?v=' + Math.max(5, v)).then(r => { if (NOW) NOW.auto = r.auto; drawAuto(); });
  });
  const autoChip = tap(el('div', 'chip', br.s, null, 'Auto'), () => {
    const nv = !(NOW && NOW.auto);
    get('api/brightness?auto=' + (nv ? 1 : 0)).then(r => { if (NOW) { NOW.auto = r.auto; NOW.brightness = r.brightness; }
      drawAuto(); br.set(r.brightness); });
  });
  const drawAuto = () => autoChip.classList.toggle('on', !!(NOW && NOW.auto));
  bind(n => { drawAuto(); br.set(n.brightness); });
  const vol = slider(qc, SI.vol, +SET.volume, (v, fin) => {
    if (fin) setSet('volume', v).then(() => get('api/sound/test'));
  });
  setHooks.push(() => vol.set(+SET.volume));

  const tiles = el('div', 'tiles', flow);
  function tile(icon, label, subFn, isOn, toggle) {
    const t = el('div', 'tile', tiles);
    el('div', 'ic', t, null, icon);
    el('div', 'tl', t, null, label);
    const s = el('div', 'ts', t);
    const draw = () => { t.classList.toggle('on', isOn()); setText(s, subFn()); };
    tap(t, () => toggle().then(draw));
    setHooks.push(draw); draw();
    return draw;
  }
  // screen saver on/off, remembering the delay it had
  tile(SI.moon, 'Screen saver', () => +SET.saver ? `After ${SET.saver} min` : 'Off', () => +SET.saver > 0, () => {
    if (+SET.saver) { localStorage.setItem('qpam.saverMins', SET.saver); return setSet('saver', '0'); }
    return setSet('saver', localStorage.getItem('qpam.saverMins') || '5');
  });
  tile(SI.notif, 'Quiet at night', () => on1('quiet_night') ? 'On' : 'Off', () => on1('quiet_night'),
       () => setSet('quiet_night', on1('quiet_night') ? '0' : '1'));
  HUB.btTile = tile(SI.bt, 'Bluetooth', () => HUB.bt ? (HUB.bt.powered ? 'On' : 'Off') : '…',
                    () => !!(HUB.bt && HUB.bt.powered),
                    () => get('api/bt/power?on=' + (HUB.bt && HUB.bt.powered ? 0 : 1)).then(() => btRefresh()));

  let c = secCard(flow, 'Connections');
  HUB.wifi = sRow(c, { icon: SI.wifi, color: COL.blue, label: 'Wi-Fi', value: '', chev: 1, onTap: () => wifiPage() });
  HUB.btr = sRow(c, { icon: SI.bt, color: COL.blue, label: 'Bluetooth', value: '', chev: 1, onTap: () => btPage() });
  HUB.ha = sRow(c, { icon: SI.home, color: COL.ha, label: 'Home Assistant', value: '', chev: 1, onTap: () => haSettingsPage() });
  HUB.mqtt = sRow(c, { icon: SI.mqtt, color: COL.mqtt, label: 'MQTT', value: '', chev: 1, onTap: () => mqttPage() });
  HUB.hk = sRow(c, { icon: SI.home, color: '#ff9500', label: 'Apple HomeKit', value: '', chev: 1, onTap: () => homekitPage() });
  HUB.phone = sRow(c, { icon: '\ue0b0', color: '#22b455', label: 'Phone', value: '', chev: 1, onTap: () => phonePage() });

  c = secCard(flow, 'Home screens');
  HUB.wx = sRow(c, { icon: '\ue430', color: '#f5a623', label: 'Weather', value: '', chev: 1, onTap: () => wxSettingsPage() });
  HUB.cruise = sRow(c, { icon: '\ue8eb', color: '#3ba4a0', label: 'Page cycling', value: '', chev: 1, onTap: () => cruisePage() });

  c = secCard(flow, 'Display & sound');
  HUB.disp = sRow(c, { icon: SI.bright, color: COL.disp, label: 'Display', value: '', chev: 1, onTap: () => displayPage() });
  HUB.snd = sRow(c, { icon: SI.notif, color: COL.sound, label: 'Sound', value: '', chev: 1, onTap: () => soundPage() });

  c = secCard(flow, 'Air readings');
  HUB.units = sRow(c, { icon: SI.units, color: COL.air, label: 'Units', value: '', chev: 1, onTap: () => unitsPage() });
  HUB.std = sRow(c, { icon: SI.grade, color: COL.air, label: 'Grading standard', value: '', chev: 1, onTap: () => standardPage() });
  HUB.off = sRow(c, { icon: SI.tune, color: COL.air, label: 'Offsets', value: '', chev: 1, onTap: () => offsetsPage() });
  HUB.co2 = sRow(c, { icon: SI.build, color: COL.air, label: 'CO₂ calibration', value: '', chev: 1, onTap: () => co2Page() });

  c = secCard(flow, 'System');
  HUB.time = sRow(c, { icon: SI.time, color: COL.sys, label: 'Date & time', value: '', chev: 1, onTap: () => timePage() });
  HUB.name = sRow(c, { icon: SI.label, color: COL.sys, label: 'Device name', value: '', chev: 1,
    onTap: () => editText('Device name', 'Letters, digits and hyphens', 'name',
      { min: 1, max: 32, check: t => /^[A-Za-z0-9][A-Za-z0-9-]*$/.test(t), bad: 'Use letters, digits and hyphens only' }) });
  HUB.dev = sRow(c, { icon: SI.code, color: COL.sys, label: 'Developer', value: '', chev: 1, onTap: () => devPage() });
  sRow(c, { icon: SI.reset, color: COL.sys, label: 'Reset', chev: 1, onTap: () => resetPage() });
  HUB.upd = sRow(c, { icon: SI.build, color: COL.sys, label: 'Software update', value: '', chev: 1, onTap: () => updatePage() });
  sRow(c, { icon: SI.info, color: COL.sys, label: 'About', chev: 1, onTap: () => aboutPage() });


  setHooks.push(hubValues);
  hubValues();
  haRefresh();
  get('api/ota/status').then(r => { OTA.st = r; hubValues(); }).catch(() => {});
  let timer = 0;
  pageShown.push(name => {
    clearInterval(timer);
    if (name !== 'settings') return;
    hubLive();
    timer = setInterval(hubLive, 5000);
  });
  return page;
}
const STD = [['0', 'China', 'GB 3095 / GB/T 18883 bands'], ['1', 'United States', 'EPA AQI bands (2024)'],
             ['2', 'Europe', 'European Air Quality Index bands']];
function hubValues() {
  if (!HUB.disp) return;
  HUB.mqtt.set(on1('mqtt') ? (SET._mqtt_status || 'On') : 'Off');
  HUB.hk.set(on1('homekit') ? 'On' : 'Off');
  HUB.disp.set(+SET.saver ? `Saver after ${SET.saver} min` : 'Saver off');
  HUB.snd.set(`Volume ${SET.volume} %`);
  HUB.units.set(`°${SET.temp_unit} · ${SET.voc_unit === 'index' ? 'VOC index' : 'eTVOC'}`);
  HUB.std.set((STD.find(s => s[0] === SET.standard) || STD[1])[1]);
  const ot = +SET.off_temp, oh = +SET.off_humi;
  HUB.off.set(ot || oh ? `${ot > 0 ? '+' : ''}${ot}° · ${oh > 0 ? '+' : ''}${oh}%` : 'None');
  HUB.co2.set(on1('co2_asc') ? 'Automatic' : 'Manual');
  HUB.time.set(SET._tz || 'UTC');
  HUB.name.set(SET.name);
  HUB.dev.set([on1('ssh') ? 'SSH' : '', on1('adb_wifi') ? 'Wi-Fi adb' : on1('adb') ? 'USB adb' : ''].filter(Boolean).join(' · '));
  HUB.wx.set(SET.wx_name || (SET.wx_lat ? 'Set' : 'Not set'));
  HUB.phone.set(phoneStatus());
  HUB.cruise.set(on1('cruise') ? `Every ${cruiseLabel()}` : 'Off');
  HUB.ha.set(HA.st ? (HA.st.signed ? (on1('out_on') || SET.x_ent ? 'Sensors on' : 'Signed in') : 'Not signed in') : '');
  if (HUB.upd) HUB.upd.set(NOW && NOW.upd ? `${NOW.upd} available` : (OTA.st && OTA.st.cur) || '');
}
function hubLive() {
  get('api/wifi/status').then(st => HUB.wifi.set(wifiLabel(st))).catch(() => {});
  btRefresh();
  get('api/settings').then(s => { SET = s; setHooks.forEach(fn => fn()); }).catch(() => {});
}
function btRefresh() {
  return get('api/bt/status').then(st => {
    HUB.bt = st;
    HUB.btr.set(!st.available ? 'Unavailable' : st.powered ? 'On' : 'Off');
    HUB.btTile();
    return st;
  }).catch(() => {});
}
const hostOf = u => u.replace(/^https?:\/\//, '').replace(/\/.*$/, '');

// ---------- Bluetooth ----------
function btPage() {
  let st = null, last = '', timer = 0;
  const { scr, flow } = sPage('Bluetooth', SI.refresh, () => scan());
  const c = secCard(flow);
  c.style.marginTop = '10px';
  const pw = sRow(c, { label: 'Bluetooth', sw: v => get('api/bt/power?on=' + (v ? 1 : 0)).then(() => { load(); if (v) scan(); }) });
  const nm = sRow(c, { label: 'Visible as', value: '' });
  // Bluetooth proxy (cog/btproxy): Home Assistant's ESPHome integration uses this adapter
  const px = secCard(flow, 'Home Assistant');
  swKey(px, { label: 'Bluetooth proxy', sub: 'Home Assistant reaches Bluetooth devices through this monitor' }, 'bt_proxy', () => setTimeout(load, 1200));
  const pxSt = sRow(px, { label: 'Status', value: '…' }), pxDev = sRow(px, { label: 'Devices in range', value: '' }),
        pxCon = sRow(px, { label: 'Connections in use', value: '' });
  const pxNote = note(flow, '');
  function drawProxy() {
    const on = on1('bt_proxy'), p = st && st.proxy, up = !!(on && p && st.powered);
    show(pxSt.r, on); show(pxDev.r, up && p.clients > 0); show(pxCon.r, up && p.clients > 0);
    pxSt.set(!st ? '…' : !st.powered ? 'Bluetooth is off' : !p ? 'Starting…' : p.clients ? 'Connected' : 'Waiting');
    if (p) { pxDev.set(String(p.devices)); pxCon.set(`${p.connections} of ${p.max}`); }
    setText(pxNote, on && up && !p.clients ? 'In Home Assistant, open Settings → Devices & services: the monitor shows up under ' +
      'Discovered as an ESPHome device. If not, add ESPHome with this monitor’s IP address.'
      : on ? 'Anyone on your network can use the proxy: it has no password.' : '');
    show(pxNote, on);
  }
  drawProxy();
  const scanTxt = el('div', 'sec', flow, null, 'Paired devices');
  const paired = el('div', 'card2', flow);
  const availT = el('div', 'sec', flow, null, 'Available devices');
  const avail = el('div', 'card2', flow);
  const hint = note(flow, 'Headphones, speakers, keyboards and sensors can be paired. Most devices need to be in pairing mode first.');
  function icon(name) {
    const n = (name || '').toLowerCase();
    return /bud|head|ear|pods|wh-|wf-|jbl|beats/.test(n) ? SI.headset : /speak|sound|boom|bose|sonos/.test(n) ? SI.speaker :
           /key|kb/.test(n) ? SI.keyboard : /mouse|mx /.test(n) ? SI.mouse : /tv|bravia|roku/.test(n) ? SI.tv :
           /watch|band|fit/.test(n) ? SI.watch : /phone|pixel|galaxy|iphone/.test(n) ? SI.phone :
           /book|laptop|thinkpad|mac/.test(n) ? SI.laptop : SI.devices;
  }
  function render(list) {
    paired.textContent = ''; avail.textContent = '';
    const named = d => d.name && !/^([0-9A-F]{2}-){5}[0-9A-F]{2}$/i.test(d.name) && d.name !== d.mac;
    const pl = list.filter(d => d.paired);
    const al = list.filter(d => !d.paired).sort((a, b) => (named(b) - named(a)) || ((b.rssi || -999) - (a.rssi || -999)));
    pl.forEach(d => sRow(paired, { icon: icon(d.name), color: COL.blue, label: d.name || d.mac, sub: 'Paired', onTap: () =>
      confirmBox('Forget this device?', d.name || d.mac, 'Forget', true, () => get('api/bt/forget?mac=' + d.mac).then(load)) }));
    al.slice(0, 30).forEach(d => sRow(avail, { icon: icon(d.name), color: '#3a3a3a', label: named(d) ? d.name : d.mac,
      sub: d.rssi ? `Signal ${d.rssi} dBm` : undefined, onTap: () => pair(d) }));
    show(scanTxt, pl.length > 0); show(paired, pl.length > 0);
    show(avail, al.length > 0);
    setText(availT, st && st.scanning ? 'Available devices · searching…' : 'Available devices');
  }
  function pair(d) {
    const t = toast(scr, `Pairing with ${named0(d)}…`, true);
    get('api/bt/pair?mac=' + d.mac).then(() => {
      let n = 0;
      const chk = setInterval(() => {
        get('api/bt/devices').then(r => {
          const x = r.devices.find(e => e.mac === d.mac);
          if ((x && x.paired) || ++n > 12) {
            clearInterval(chk); t.remove();
            toast(scr, x && x.paired ? 'Paired' : 'Pairing failed. Is the device in pairing mode?', x && x.paired ? ICW.ok : ICW.err, 2500);
            load();
          }
        });
      }, 2000);
    });
  }
  const named0 = d => d.name || d.mac;
  function load() {
    return get('api/bt/status').then(s => {
      st = s; HUB.bt = s;
      pw.on(s.powered); nm.set(s.name || '');
      show(pw.r, true);
      drawProxy();
      if (!s.available) { pw.setSub && pw.setSub('No Bluetooth controller'); }
      return s.powered ? get('api/bt/devices') : { devices: [] };
    }).then(r => {
      const j = JSON.stringify(r.devices) + (st && st.scanning);
      if (j !== last) { last = j; render(r.devices); }
      show(hint, !!(st && st.powered));
      show(availT, !!(st && st.powered)); show(avail, !!(st && st.powered) && avail.children.length > 0);
    }).catch(() => {});
  }
  function scan() { if (st && st.powered) get('api/bt/scan').then(() => setTimeout(load, 800)); }
  load().then(() => scan());
  timer = setInterval(load, 2500);
  scr._dispose = () => { clearInterval(timer); btRefresh(); };
  push(scr);
}

// ---------- Apple HomeKit ----------
// QR code, version 1-M (21 x 21, up to 20 letters and digits): all a HomeKit setup code needs
function qr1(text) {
  const A = '0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ $%*+-./:', bits = [];
  const put = (v, n) => { while (n--) bits.push(v >> n & 1); };
  put(2, 4); put(text.length, 9);
  for (let i = 0; i < text.length; i += 2)
    i + 1 < text.length ? put(A.indexOf(text[i]) * 45 + A.indexOf(text[i + 1]), 11) : put(A.indexOf(text[i]), 6);
  put(0, Math.min(4, 128 - bits.length));
  while (bits.length % 8) bits.push(0);
  for (let p = 0xec; bits.length < 128; p ^= 0xec ^ 0x11) put(p, 8);
  // error correction: 10 bytes, GF(256) with 0x11d
  const mul = (a, b) => { let r = 0; for (; b; b >>= 1) { if (b & 1) r ^= a; a = a << 1 ^ (a & 128 ? 0x11d : 0); } return r; };
  let g = [1];
  for (let i = 0, r = 1; i < 10; i++, r = mul(r, 2)) {
    const n = g.concat(0); g.forEach((c, k) => { n[k + 1] ^= mul(c, r); }); g = n;
  }
  const ec = Array(10).fill(0);
  for (let i = 0; i < 16; i++) {
    const f = parseInt(bits.slice(i * 8, i * 8 + 8).join(''), 2) ^ ec.shift();
    ec.push(0); for (let k = 0; k < 10; k++) ec[k] ^= mul(g[k + 1], f);
  }
  ec.forEach(v => put(v, 8));
  const m = Array.from({ length: 21 }, () => Array(21).fill(null));
  for (const [y0, x0] of [[0, 0], [0, 14], [14, 0]])
    for (let y = -1; y < 8; y++) for (let x = -1; x < 8; x++) if (m[y0 + y] && x0 + x >= 0 && x0 + x < 21) {
      const d = Math.max(Math.abs(y - 3), Math.abs(x - 3));
      m[y0 + y][x0 + x] = d === 3 || d < 2 ? 1 : 0;
    }
  for (let i = 8; i < 13; i++) m[6][i] = m[i][6] = i & 1 ^ 1;
  // format: level M, mask 0
  let f = 0; for (let i = 0; i < 10; i++) f = f << 1 ^ (f >> 9) * 0x537;
  f = f ^ 0x5412;
  for (let i = 0; i < 15; i++) {
    const v = f >> i & 1;
    if (i < 6) m[i][8] = v; else if (i < 8) m[i + 1][8] = v; else m[6 + i][8] = v;
    if (i < 8) m[8][20 - i] = v; else if (i === 8) m[8][7] = v; else m[8][14 - i] = v;
  }
  m[13][8] = 1;
  let k = 0, up = true;
  for (let x = 20; x > 0; x -= 2, up = !up) {
    if (x === 6) x--;
    for (let j = 0; j < 21; j++) for (let s = 0; s < 2; s++) {
      const y = up ? 20 - j : j, c = x - s;
      if (m[y][c] === null) m[y][c] = (bits[k++] || 0) ^ ((y + c) % 2 === 0 ? 1 : 0);
    }
  }
  return m;
}
function homekitPage() {
  const { scr, flow } = sPage('Apple HomeKit');
  const c = secCard(flow);
  c.style.marginTop = '10px';
  swKey(c, { label: 'HomeKit', sub: 'The Home app on iPhone, iPad and Mac reads this monitor' }, 'homekit', () => { draw(null); setTimeout(load, 1200); });
  const stR = sRow(c, { label: 'Status', value: '…' });
  const box = el('div', 'hkbox', flow), cv = el('canvas', null, box), side = el('div', 'hkside', box);
  el('small', null, side, null, 'Setup code');
  const code = el('b', null, side, null, '');
  el('p', null, side, null, 'In the Home app tap + and Add Accessory, then point the camera at this code. The iPhone has to be on the same Wi-Fi network.');
  const warn = note(flow, 'The Home app will say that this accessory is not certified. Tap Add Anyway.');
  const rc = secCard(flow), rm = sRow(rc, { label: 'Remove from HomeKit', sub: 'Ends all pairings and makes a new setup code', chev: 1, onTap: () =>
    confirmBox('Remove from HomeKit?', 'The Home app loses this monitor. Delete it there as well.', 'Remove', true,
      () => get('api/homekit/reset').then(() => setTimeout(load, 1500))) });
  let shown = '';
  function draw(r) {
    const on = on1('homekit'), h = on && r && r.run;
    show(stR.r, on); show(box, !!(h && !h.paired)); show(warn, !!(h && !h.paired)); show(rc, !!h); show(rm.r, !!h);
    stR.set(!h ? 'Starting…' : h.pairing && !h.paired ? 'Pairing…' : h.locked && !h.paired ? 'Locked: too many wrong codes' :
      !h.paired ? 'Ready to pair' : h.clients ? 'Connected' : 'Paired');
    if (!h || h.uri === shown) return;
    shown = h.uri; setText(code, h.code);
    const m = qr1(h.uri), z = 9, g = cv.getContext('2d');
    cv.width = cv.height = 29 * z;
    g.fillStyle = '#fff'; g.fillRect(0, 0, cv.width, cv.height); g.fillStyle = '#000';
    m.forEach((row, y) => row.forEach((v, x) => { if (v) g.fillRect((x + 4) * z, (y + 4) * z, z, z); }));
  }
  function load() { return get('api/homekit').then(draw).catch(() => {}); }
  draw(null); load();
  const timer = setInterval(load, 2000);
  scr._dispose = () => clearInterval(timer);
  push(scr);
}

// ---------- Home Assistant ----------
// No dashboard on the Panel (too heavy for it): the Panel reports to HA over MQTT, and with a
// sign-in it reads HA sensors itself, e.g. an outdoor thermometer shown next to the indoor value.
const HA = { st: null };
function haRefresh() {
  return get('api/ha/status').then(r => { HA.st = r; hubValues(); return r; }).catch(() => null);
}
function haSignIn(backTo) {
  if (!/^http:\/\//.test(SET.ha_url)) { toast(stack[stack.length - 1], 'Set an http:// address first', ICW.err, 2500); return; }
  textEntry({ title: 'Home Assistant', hint: 'User name', go: 'Next', min: 1, max: 64 }, user => {
    textEntry({ title: 'Home Assistant', hint: `Password for ${user}`, secret: true, go: 'Sign in', min: 1, max: 128 }, (pass, scr) => {
      const t = toast(scr, 'Signing in…', true);
      get(`api/ha/login?user=${enc(user)}&pass=${enc(pass)}`).then(r => {
        t.remove();
        if (!r.ok) { toast(scr, r.error || 'Sign-in failed', ICW.err, 2800); return; }
        haRefresh().then(() => setHooks.forEach(f => f()));
        popTo(backTo);
      }).catch(() => { t.remove(); toast(scr, 'Home Assistant did not answer', ICW.err, 2800); });
    });
  });
}
// pick one HA sensor (temperature or humidity) from HA's own list
function haSensorPage(title, cls, key) {
  const { scr, flow } = sPage(title);
  const card = secCard(flow);
  card.style.marginTop = '10px';
  const wait = sRow(card, { label: 'Loading the sensors from Home Assistant…' });
  get('api/ha/sensors?cls=' + cls).then(r => {
    wait.r.remove();
    if (!r.ok) { sRow(card, { label: r.error || 'Could not read the sensors' }); return; }
    const pick = id => setSet(key, id).then(() => setTimeout(pop, 200));
    const none = sRow(card, { label: 'None', onTap: () => pick('') });
    none.ck = el('div', 'ic', none.r, { fontSize: '38px', color: COL.blue }, SI.check);
    show(none.ck, !SET[key]);
    if (!r.list.length) sRow(card, { label: 'No ' + cls + ' sensors found' });
    r.list.sort((p, q) => p.name.localeCompare(q.name)).forEach(x => {
      const a = sRow(card, { label: x.name, sub: x.id, value: `${x.v} ${x.u}`.trim(), onTap: () => pick(x.id) });
      if (x.id === SET[key]) el('div', 'ic', a.r, { fontSize: '38px', color: COL.blue }, SI.check);
    });
  }).catch(() => { wait.set(''); setText(wait.lab, 'Home Assistant did not answer'); });
  push(scr);
}
function haSettingsPage() {
  const { scr, flow } = sPage('Home Assistant');
  const c = secCard(flow);
  c.style.marginTop = '10px';
  const addr = sRow(c, { label: 'Address', value: SET.ha_url, chev: 1, onTap: () =>
    editText('Home Assistant address', 'For example http://192.168.1.10:8123', 'ha_url',
             { min: 8, check: t => /^http:\/\/[^\s/]+(:\d+)?\/?$/.test(t), bad: 'Use http://host:port' }) });
  const acc = sRow(c, { label: 'Account', value: '' });
  const si = sRow(c, { label: 'Sign in', chev: 1, onTap: () => {
    if (HA.st && HA.st.signed) confirmBox('Sign out?', 'The outdoor readings stop until you sign in again.', 'Sign out', true,
      () => get('api/ha/logout').then(haRefresh).then(draw));
    else haSignIn(stack.length - 1);
  } });

  const c2 = secCard(flow, 'Outdoor');
  const sw = swKey(c2, { label: 'Show outdoor readings', sub: 'Next to the indoor temperature and humidity' }, 'out_on');
  const ts = sRow(c2, { label: 'Temperature sensor', value: '', chev: 1, onTap: () => haSensorPage('Temperature sensor', 'temperature', 'out_temp') });
  const hs = sRow(c2, { label: 'Humidity sensor', value: '', chev: 1, onTap: () => haSensorPage('Humidity sensor', 'humidity', 'out_humi') });
  const now = sRow(c2, { label: 'Now', value: '' });

  // extra tile: a Home Assistant pressure sensor in place of one of the air tiles
  const X_SLOTS = [S.co2, S.noise, S.pm25, S.pm10, S.tvoc];
  const c3 = secCard(flow, 'Extra tile');
  const xs = sRow(c3, { label: 'Pressure sensor', value: '', chev: 1, onTap: () => haSensorPage('Pressure sensor', 'pressure', 'x_ent') });
  const xr = sRow(c3, { label: 'Replaces', value: '', chev: 1, onTap: () => choicePage('Replaces',
    X_SLOTS.map(s => [String(s), META.sensors[s].title || META.sensors[s].name]), String(SET.x_slot),
    v => setSet('x_slot', v), 'The chosen tile shows the Home Assistant sensor instead. Its own readings are still ' +
    'measured, kept in the history and sent over MQTT.') });
  const xn = sRow(c3, { label: 'Now', value: '' });
  note(flow, 'The Panel reads the chosen sensors from Home Assistant every minute. It sends its own readings to ' +
             'Home Assistant through MQTT (Settings > MQTT), where it can also be controlled: screen, brightness, ' +
             'screen saver, volume, a chime and messages on the screen.');
  function draw() {
    addr.set(SET.ha_url);
    const signed = !!(HA.st && HA.st.signed);
    acc.set(HA.st ? (signed ? `${HA.st.user || 'Signed in'} · ${HA.st.status}` : HA.st.status) : '…');
    setText(si.lab.firstChild, signed ? 'Sign out' : 'Sign in');
    sw.on(on1('out_on'));
    const short = id => id ? id.replace(/^sensor\./, '') : 'None';
    ts.set(short(SET.out_temp)); hs.set(short(SET.out_humi));
    const o = NOW && NOW.out;
    now.set(o && (o.ht || o.hh) ? [o.ht ? o.t + o.tu : '', o.hh ? o.h + ' %' : ''].filter(Boolean).join(' · ') : 'Off');
    [ts, hs, now].forEach(r => r.r.classList.toggle('dim', !signed));
    xs.set(short(SET.x_ent));
    const xm = META.sensors[+SET.x_slot];
    xr.set(xm ? (xm.title || xm.name) : '');
    const x = NOW && NOW.x;
    xn.set(x && x.on ? `${x.t} ${x.u}`.trim() : 'Off');
    [xs, xr, xn].forEach(r => r.r.classList.toggle('dim', !signed));
  }
  draw();
  haRefresh().then(draw);
  setHooks.push(draw);
  const t = setInterval(draw, 3000);
  scr._dispose = () => { clearInterval(t); const i = setHooks.indexOf(draw); if (i >= 0) setHooks.splice(i, 1); };
  push(scr);
}

// ---------- Software update (GitHub releases) ----------
const OTA = { st: null };
const OTA_TXT = {
  idle: 'Not checked yet', checking: 'Checking…', preparing: 'Preparing…', uptodate: 'Up to date', available: 'Update available',
  downloading: 'Downloading…', verifying: 'Checking the download…', installing: 'Installing…',
  ready: 'Restart to finish', usb: 'Needs a USB update', error: 'Failed',
};
function updatePage() {
  const { scr, flow } = sPage('Software update');
  const c = secCard(flow);
  c.style.marginTop = '10px';
  const cur = sRow(c, { label: 'Installed', value: '' });
  const st = sRow(c, { label: 'Status', value: '' });
  const nv = sRow(c, { label: 'Latest', value: '' });
  const prog = el('div', 'otabar', flow); const fill = el('i', null, prog);
  const msg = el('div', 'note', flow, { whiteSpace: 'pre-line' });
  const btn = button(flow, 'Check for updates', 'blue', () => act());
  const c2 = secCard(flow, 'Options');
  swKey(c2, { label: 'Check every day', sub: 'Shows a note when a new version is out; installs only when you tap' }, 'ota_auto');
  const src = sRow(c2, { label: 'Source', value: '', chev: 1, onTap: () => editText('Update source', 'GitHub owner/repository',
    'ota_repo', { min: 3, max: 100, check: t => /^[\w.-]+\/[\w.-]+$/.test(t), bad: 'Use owner/repository' }) });
  note(flow, 'Updates come from the GitHub releases of the source. The new system is written next to the running one ' +
             'and checked before the restart; if it does not start properly twice, the Panel goes back to this version.');
  let notes = null;
  function act() {
    const s = OTA.st && OTA.st.state;
    if (OTA.st && OTA.st.busy) return;
    if (s === 'available') confirmBox(`Install ${OTA.st.new}?`, 'Downloads about 180 MB, then asks you to restart.',
      'Install', false, () => get('api/ota/install').then(r => { poll(); if (r.ok) otaScreen(); }));
    else if (s === 'ready') confirmBox('Restart now?', 'The Panel restarts into the new version (about 30 s).', 'Restart', false,
      () => get('api/ota/restart'));
    else get('api/ota/check').then(r => { if (!r.ok) toast(scr, r.err || 'Could not check', ICW.err, 2500); poll(); });
  }
  function draw() {
    const o = OTA.st || {};
    cur.set(o.cur || '…');
    st.set(OTA_TXT[o.state] || o.state || '');
    nv.set(o.new || '–');
    src.set(SET.ota_repo || 'Not set');
    const dl = o.state === 'downloading' && o.total > 0;
    show(prog, dl);
    if (dl) fill.style.width = px(Math.round(560 * Math.min(1, (o.got || 0) / o.total)));
    setText(msg, [o.msg, o.notes ? 'What’s new: ' + o.notes : ''].filter(Boolean).join('\n'));
    show(msg, !!(o.msg || o.notes));
    const label = o.busy ? 'Working…' : o.state === 'available' ? `Install ${o.new}` :
                  o.state === 'ready' ? 'Restart now' : 'Check for updates';
    setText(btn, label);
    btn.classList.toggle('dis', !!o.busy);
    void notes;
  }
  function poll() { return get('api/ota/status').then(r => { OTA.st = r; draw(); hubValues(); }).catch(() => {}); }
  draw(); poll();
  const t = setInterval(poll, 1500);
  setHooks.push(draw);
  scr._dispose = () => { clearInterval(t); const i = setHooks.indexOf(draw); if (i >= 0) setHooks.splice(i, 1); };
  push(scr);
}

// ---------- MQTT ----------
function mqttPage() {
  const { scr, flow } = sPage('MQTT');
  const c = secCard(flow);
  c.style.marginTop = '10px';
  swKey(c, { label: 'Send readings', sub: 'Every minute, with Home Assistant discovery' }, 'mqtt');
  const c2 = secCard(flow, 'Broker');
  const host = sRow(c2, { label: 'Address', value: '', chev: 1, onTap: () => editText('Broker address', 'IP address or host name', 'mqtt_host', { min: 1 }) });
  const port = sRow(c2, { label: 'Port', value: '', chev: 1, onTap: () => editText('Broker port', 'Usually 1883', 'mqtt_port',
    { min: 1, max: 5, check: t => /^\d+$/.test(t) && +t > 0 && +t < 65536, bad: 'Use a number from 1 to 65535' }) });
  const user = sRow(c2, { label: 'User name', value: '', chev: 1, onTap: () => editText('MQTT user name', 'Leave empty for none', 'mqtt_user') });
  const pass = sRow(c2, { label: 'Password', value: '', chev: 1, onTap: () => editText('MQTT password', 'Leave empty for none', 'mqtt_pass', { secret: true }) });
  const room = sRow(c2, { label: 'Room in Home Assistant', value: '', chev: 1, onTap: () => editText('Room', 'For example Living Room', 'mqtt_room', { max: 40 }) });
  const c3 = secCard(flow, 'Status');
  const stat = sRow(c3, { label: 'Last report', value: '' });
  button(flow, 'Send now', 'blue', () => {
    get('api/mqtt/publish').then(() => setTimeout(() => get('api/settings').then(s => { SET = s; setHooks.forEach(f => f()); }), 2500));
    toast(scr, 'Sending…', ICW.ok, 1500);
  });
  note(flow, 'Home Assistant picks the monitor up by itself through MQTT discovery (needs the MQTT integration).');
  function draw() {
    host.set(SET.mqtt_host || 'Not set'); port.set(SET.mqtt_port); user.set(SET.mqtt_user || 'None');
    pass.set(SET.mqtt_pass ? '••••••' : 'None');
    stat.set(on1('mqtt') ? (SET._mqtt_status || 'Waiting') : 'Off');
    room.set(SET.mqtt_room || 'None');
  }
  draw();
  setHooks.push(draw);
  const t = setInterval(() => get('api/settings').then(s => { SET = s; draw(); }), 5000);
  scr._dispose = () => { clearInterval(t); const i = setHooks.indexOf(draw); if (i >= 0) setHooks.splice(i, 1); };
  push(scr);
}

// ---------- Display ----------
function displayPage() {
  const { scr, flow } = sPage('Display');
  const c = secCard(flow);
  c.style.marginTop = '10px';
  const au = sRow(c, { label: 'Automatic brightness', sub: 'Follows the light in the room', sw: v =>
    get('api/brightness?auto=' + (v ? 1 : 0)).then(r => { if (NOW) NOW.auto = r.auto; }) });
  au.on(NOW && NOW.auto);
  swKey(c, { label: 'Battery percentage', sub: 'Next to the battery icon' }, 'batt_pct');
  swKey(c, { label: 'Pixel shift', sub: 'Moves the picture by a few pixels now and then, against image retention' },
        'pixel_shift', () => pixelShift(true));
  const c2 = secCard(flow, 'Screen saver');
  const after = sRow(c2, { label: 'Start after', value: '', chev: 1, onTap: () => choicePage('Start after',
    [['0', 'Never'], ['1', '1 minute'], ['5', '5 minutes'], ['10', '10 minutes'], ['15', '15 minutes'], ['30', '30 minutes']],
    SET.saver, v => setSet('saver', v)) });
  const style = sRow(c2, { label: 'Style', value: '', chev: 1, onTap: () => choicePage('Style',
    SAVER_STYLES,
    SET.saver_style, v => setSet('saver_style', v)) });
  swKey(c2, { label: 'Screen off at night', sub: 'Turns the screen off when the room is dark' }, 'night_off');
  button(flow, 'Preview screen saver', '', () => { pop(); setTimeout(() => saverShow(true), 320); });
  const draw = () => {
    after.set(+SET.saver ? `${SET.saver} min` : 'Never');
    style.set((SAVER_STYLES.find(x => x[0] === SET.saver_style) || SAVER_STYLES[1])[1]);
  };
  draw();
  setHooks.push(draw);
  scr._dispose = () => { const i = setHooks.indexOf(draw); if (i >= 0) setHooks.splice(i, 1); };
  push(scr);
}

// ---------- Sound & alerts ----------
function soundPage() {
  const { scr, flow } = sPage('Sound');
  const qc = el('div', 'qc', flow, { marginTop: '10px' });
  slider(qc, SI.vol, +SET.volume, (v, fin) => { if (fin) setSet('volume', v).then(() => get('api/sound/test')); });
  const c = secCard(flow);
  c.style.marginTop = '16px';
  swKey(c, { label: 'Quiet at night', sub: 'No chime for Home Assistant messages in a dark room' }, 'quiet_night');
  sRow(c, { label: 'Play test sound', chev: 1, onTap: () => get('api/sound/test') });
  note(flow, 'The monitor chimes when Home Assistant sends a message or presses its Chime button.');
  push(scr);
}

// ---------- air readings ----------
function reloadUi(scr) { toast(scr, 'Applying…', true); setTimeout(() => location.reload(), 400); }
function unitsPage() {
  const { scr, flow } = sPage('Units');
  const c = secCard(flow, 'Temperature');
  const tc = sRow(c, { label: 'Celsius (°C)', onTap: () => pick('temp_unit', 'C') });
  const tf = sRow(c, { label: 'Fahrenheit (°F)', onTap: () => pick('temp_unit', 'F') });
  const c2 = secCard(flow, 'Volatile organic compounds');
  const ve = sRow(c2, { label: 'eTVOC', sub: 'The scale the original firmware showed', onTap: () => pick('voc_unit', 'etvoc') });
  const vi = sRow(c2, { label: 'VOC index', sub: 'Sensirion index, 100 = the room’s usual air', onTap: () => pick('voc_unit', 'index') });
  const ck = [tc, tf, ve, vi].map(a => el('div', 'ic', a.r, { fontSize: '38px', color: COL.blue }, SI.check));
  const draw = () => { show(ck[0], SET.temp_unit !== 'F'); show(ck[1], SET.temp_unit === 'F');
                       show(ck[2], SET.voc_unit !== 'index'); show(ck[3], SET.voc_unit === 'index'); };
  function pick(k, v) { if (SET[k] === v) return; setSet(k, v).then(() => { draw(); reloadUi(scr); }); }
  draw();
  push(scr);
}
function standardPage() {
  choicePage('Grading standard', STD, SET.standard, v => {
    if (v !== SET.standard) setSet('standard', v).then(() => reloadUi(stack[stack.length - 1]));
  }, 'Sets the PM2.5 and PM10 bands and colours.');
}
function offsetsPage() {
  const { scr, flow } = sPage('Offsets');
  const c = secCard(flow);
  c.style.marginTop = '10px';
  const F = SET.temp_unit === 'F';
  sRow(c, { label: 'Temperature', right: stepper({ get: () => +SET.off_temp, set: v => setSet('off_temp', v),
    min: -5, max: 5, step: 0.1, fmt: v => `${v > 0 ? '+' : ''}${F ? (v * 1.8).toFixed(1) : v.toFixed(1)}°` }) });
  sRow(c, { label: 'Humidity', right: stepper({ get: () => +SET.off_humi, set: v => setSet('off_humi', v),
    min: -10, max: 10, step: 1, fmt: v => `${v > 0 ? '+' : ''}${v} %` }) });
  note(flow, 'Added to what the sensors measure, before anything is shown or stored. Use it to match a reference ' +
             'thermometer; the case warms the sensor slightly.');
  push(scr);
}
function co2Page() {
  const { scr, flow } = sPage('CO₂ calibration');
  const c = secCard(flow);
  c.style.marginTop = '10px';
  swKey(c, { label: 'Automatic calibration', sub: 'Assumes fresh air (about 420 ppm) at least once a week' }, 'co2_asc');
  button(flow, 'Calibrate to fresh air now', 'blue', () => confirmBox('Calibrate to 420 ppm?',
    'Put the monitor outdoors or next to an open window for at least 3 minutes first. The current reading becomes 420 ppm.',
    'Calibrate', false, () => {
      const t = toast(scr, 'Calibrating…', true);
      get('api/co2/frc?ppm=420').then(r => {
        t.remove();
        toast(scr, r.ok ? `Done. Correction ${r.correction > 0 ? '+' : ''}${r.correction} ppm` : 'Calibration failed', r.ok ? ICW.ok : ICW.err, 3000);
      }).catch(() => { t.remove(); toast(scr, 'Calibration failed', ICW.err, 3000); });
    }));
  note(flow, 'Turn automatic calibration off in rooms that never get fresh air, such as a closed bedroom in winter.');
  push(scr);
}

// ---------- system ----------
function timePage() {
  const { scr, flow } = sPage('Date & time');
  const c = secCard(flow);
  c.style.marginTop = '10px';
  const tz = sRow(c, { label: 'Time zone', value: '', chev: 1, onTap: () => tzPick() });
  swKey(c, { label: '24-hour clock' }, 'clock24', () => clocks.forEach(fn => fn(localNow())));
  const nt = swKey(c, { label: 'Set automatically', sub: '' }, 'ntp');
  const draw = () => { tz.set(SET._tz || 'UTC'); nt.setSub(on1('ntp') ? (SET._synced ? 'Synchronized with the internet' : 'Not synchronized yet') : 'Off'); };
  draw();
  setHooks.push(draw);
  scr._dispose = () => { const i = setHooks.indexOf(draw); if (i >= 0) setHooks.splice(i, 1); };
  push(scr);
}
function tzPick() {
  get('api/timezones').then(list => {
    const regions = [...new Set(list.map(z => z.includes('/') ? z.split('/')[0] : 'Other'))];
    const { scr, flow } = sPage('Region');
    const c = secCard(flow);
    c.style.marginTop = '10px';
    regions.forEach(r => sRow(c, { label: r, chev: 1, onTap: () => {
      const zones = list.filter(z => (z.includes('/') ? z.split('/')[0] : 'Other') === r);
      const p = sPage(r);
      const c2 = secCard(p.flow);
      c2.style.marginTop = '10px';
      zones.forEach(z => sRow(c2, { label: z.includes('/') ? z.slice(r.length + 1).replace(/_/g, ' ') : z,
        value: z === SET._tz ? 'Current' : undefined, onTap: () => {
          const t = toast(p.scr, 'Setting time zone…', true);
          setSet('tz', z).then(() => setTimeout(() => get('api/settings').then(s => {
            SET = s; setHooks.forEach(f => f()); t.remove(); refresh(); popTo(stack.length - 3);
          }), 600));
        } }));
      push(p.scr);
    } }));
    push(scr);
  });
}
function devPage() {
  const { scr, flow } = sPage('Developer');
  const c = secCard(flow);
  c.style.marginTop = '10px';
  swKey(c, { label: 'USB debugging', sub: 'adb over the USB port' }, 'adb');
  const wf = swKey(c, { label: 'Wi-Fi debugging', sub: '' }, 'adb_wifi', () => drawWf());
  const drawWf = () => get('api/wifi/status').then(st => wf.setSub(on1('adb_wifi')
    ? `adb connect ${st.ip || '<IP>'}:5555. No password: anyone on your network gets a root shell.`
    : 'adb over the network (port 5555), no password')).catch(() => {});
  drawWf();

  // SSH: dropbear, keys only (no passwords); keys from a GitHub account or adb push
  const cs = secCard(flow, 'SSH');
  const ssw = swKey(cs, { label: 'SSH', sub: '' }, 'ssh', () => setTimeout(sshDraw, 800));
  const sk = sRow(cs, { label: 'Keys', value: '…' });
  sRow(cs, { label: 'Add keys from GitHub', chev: 1, onTap: () =>
    textEntry({ title: 'GitHub user', hint: 'Adds the public keys of github.com/<user>.keys', go: 'Add', min: 1, max: 39 },
      (u, s2) => { get('api/ssh/github?user=' + enc(u)).then(() => { toast(s2, 'Fetching keys…', ICW.ok, 1500);
        setTimeout(() => { pop(); sshDraw(); }, 1600); setTimeout(sshDraw, 6000); }); }) });
  sRow(cs, { label: 'Remove all keys', chev: 1, onTap: () => confirmBox('Remove all SSH keys?',
    'Nobody can log in over SSH until a key is added again.', 'Remove', true,
    () => get('api/ssh/clear').then(() => setTimeout(sshDraw, 600))) });
  const sshNote = note(flow, '');
  function sshDraw() {
    Promise.all([get('api/ssh/status'), get('api/wifi/status')]).then(([s, w]) => {
      ssw.on(!!s.on);
      sk.set(s.keys ? `${s.keys} key${s.keys > 1 ? 's' : ''}` : 'None');
      ssw.setSub(s.on ? `ssh root@${w.ip || '<IP>'}` : 'Log in with a key, no passwords');
      setText(sshNote, [s.msg, s.keys ? '' : 'No keys yet: add them from GitHub, or put them in /data/ssh/authorized_keys (adb push).',
                        s.fp ? 'Host key: ' + s.fp : ''].filter(Boolean).join('\n'));
    }).catch(() => {});
  }
  sshNote.style.whiteSpace = 'pre-line';
  sshDraw();

  // your own interface and back end: /data/custom/custom.conf (custom.inc.c, qpam-custom;
  // the firmware repo's docs/CUSTOMIZE.md)
  const cu = secCard(flow, 'Your own interface');
  const cuUi = sRow(cu, { label: 'Interface', value: '…' });
  const cuBe = sRow(cu, { label: 'Back end', value: '…' });
  const cuSw = sRow(cu, { label: '', chev: 1, onTap: () => {
    if (!cuSw.act) return;
    toast(scr, cuSw.act === 'off' ? 'Back to the built-in interface…' : 'Loading your interface…', true);
    get('api/custom/set?on=' + (cuSw.act === 'on' ? 1 : 0)).catch(() => {});
  } });
  const cuNote = note(flow, '');
  cuNote.style.whiteSpace = 'pre-line';
  const short = p => p.replace(/\/+$/, '');
  get('api/custom/status').then(r => {
    cuUi.set(r.ui_custom ? short(r.ui) : 'Built-in');
    cuBe.set(r.backend_custom ? short(r.backend) : 'Built-in');
    cuSw.act = r.conf === 'on' ? (r.ui_conf || r.backend_conf ? 'off' : '') : r.conf === 'off' ? 'on' : '';
    setText(cuSw.lab, cuSw.act === 'off' ? 'Back to built-in' : cuSw.act === 'on' ? 'Use mine again' : 'Not set up');
    cuSw.lab.style.color = cuSw.act ? '' : 'rgba(255,255,255,.45)';
    setText(cuNote, [r.note,
      'Put a complete interface folder or a back end build on the monitor and name them in ' +
      '/data/custom/custom.conf (UI=… and BACKEND=…), then run qpam-custom apply over SSH or adb.',
      'Stuck? Press the top button 5 times quickly to go back to the built-in interface.'].filter(Boolean).join('\n'));
  }).catch(() => { cuUi.set('Not available'); cuBe.set(''); });

  // system changes (apt install, /etc): RAM, or kept in /data/root (board/flash/init, PERSIST=1)
  const cp = secCard(flow, 'System changes');
  const pk = sRow(cp, { label: 'Keep system changes', sub: 'Packages and files you change stay after a restart', sw: v =>
    get('api/custom/persist?on=' + (v ? 1 : 0)).then(r => { drawKeep(r);
      if (r.persist_next !== r.persist) confirmBox('Restart now?', v ? 'System changes are kept from the next start on. Anything changed since the last start is lost once more.'
        : 'The next start runs the clean system. The kept changes stay on the monitor and return when you turn this on again.',
        'Restart', false, () => { toast(scr, 'Restarting…', true); get('api/system?do=restart'); }); }) });
  const pkNote = note(flow, '');
  function drawKeep(r) {
    pk.on(!!r.persist_next);
    setText(pkNote, (r.persist_note ? 'Turned off by itself: ' + r.persist_note.replace(/^turned off at /, '') + '. ' : '') +
      (r.persist_next !== r.persist ? 'Takes effect at the next restart. ' : '') +
      'A new firmware version starts with a clean system; your last changes move to /data/root/old.');
  }
  get('api/custom/status').then(drawKeep).catch(() => {});

  const c2 = secCard(flow);
  c2.style.marginTop = '16px';
  sRow(c2, { label: 'Restart', chev: 1, onTap: () => confirmBox('Restart the monitor?', '', 'Restart', false,
    () => { toast(scr, 'Restarting…', true); get('api/system?do=restart'); }) });
  sRow(c2, { label: 'Restart into recovery', chev: 1, onTap: () => confirmBox('Restart into recovery?',
    'The monitor starts the factory firmware kept in its recovery partition, with your data. ' +
    'Restart again to return to the installed firmware.', 'Restart', false,
    () => { toast(scr, 'Restarting…', true); get('api/system?do=recovery'); }) });
  sRow(c2, { label: 'Restart into USB flashing mode', chev: 1, onTap: () => confirmBox('USB flashing mode?',
    'The monitor restarts into the Rockchip loader for upgrade_tool. Hold the top button or flash to leave it.',
    'Restart', true, () => { toast(scr, 'Restarting…', true); get('api/system?do=loader'); }) });
  push(scr);
}
function resetPage() {
  const { scr, flow } = sPage('Reset');
  const c = secCard(flow);
  c.style.marginTop = '10px';
  sRow(c, { label: 'Erase settings and data', sub: 'Keeps the installed firmware', chev: 1, onTap: () =>
    confirmBox('Erase settings and data?', 'Settings, history, the saved Wi-Fi network, the Home Assistant sign-in ' +
               'and your own interface files are erased, then the monitor restarts.', 'Erase', true, () => {
      localStorage.clear();
      toast(scr, 'Erasing…', true);
      get('api/system?do=reset');
    }) });
  const fr = sRow(c, { label: 'Factory reset', sub: 'Checking…', chev: 1, onTap: () => {
    if (!fac.ok) { toast(scr, 'No factory firmware on this monitor', ICW.err, 2500); return; }
    confirmBox('Factory reset?', `The monitor goes back to the factory firmware (${fac.version}) and erases ` +
               'everything: settings, history, the saved Wi-Fi network and the Home Assistant sign-in.',
               'Reset', true, () => go());
  } });
  let fac = {};
  get('api/factory/info').then(r => { fac = r;
    fr.setSub(r.ok ? `Back to the factory firmware, ${r.version}, and erase everything` : 'No factory firmware found');
  }).catch(() => fr.setSub('Not available'));
  note(flow, 'The factory firmware is kept in its own part of the storage, written only by a USB update. ' +
             'Software updates over Wi-Fi do not change it.');
  push(scr);
  function go() {
    localStorage.clear();
    const t = toast(scr, 'Checking the factory firmware…', true);
    get('api/factory/reset');
    const iv = setInterval(() => get('api/factory/status').then(st => {
      const msg = t.lastChild;
      if (st.msg) setText(msg, st.msg + '…');
      if (st.state === 'error') { clearInterval(iv); t.remove(); toast(scr, st.msg || 'Factory reset failed', ICW.err, 4000); }
    }).catch(() => {}), 1500);
  }
}

// ---------- overlays: screen saver ----------
const SAVER = { el: null, on: false, dark: false, last: Date.now(), eat: false, eatClick: 0 };
// flip card: v is a string (one big value across both halves) or [top, bottom] (two small lines)
function flipCard(parent, cls, x, y, w, h) {
  const c = el('div', 'fc ' + cls, parent, { left: px(x), top: px(y), width: px(w), height: px(h) });
  const inn = el('div', 'in', c);
  let H = h - 8;
  const mk = (pos, f) => { const d = el('div', 'h ' + pos + (f ? ' f' : ''), inn); return { d, s: el('span', null, d) }; };
  const st = mk('t'), sb = mk('b'), ft = mk('t', 1), fb = mk('b', 1);
  el('div', 'axis', inn);
  show(ft.d, false); show(fb.d, false);
  const put = (o, pos, v) => {
    if (Array.isArray(v)) {
      const i = pos === 't' ? 0 : 1;
      o.s.textContent = v[i];
      Object.assign(o.s.style, { top: '0', lineHeight: px(H / 2), fontSize: i ? '48px' : '30px' });
    } else {
      o.s.textContent = v;
      Object.assign(o.s.style, { top: pos === 't' ? '0' : px(-H / 2), lineHeight: px(H) });
    }
  };
  let cur = null;
  return {
    resize(ny, nh) { c.style.top = px(ny); c.style.height = px(nh); H = nh - 8; const v = cur; cur = null; if (v) this.set(JSON.parse(v), false); },
    set(v, animate) {
      const k = JSON.stringify(v);
      if (k === cur) return;
      const old = cur === null ? null : JSON.parse(cur);
      cur = k;
      if (!animate || old === null) { put(st, 't', v); put(sb, 'b', v); return; }
      // the top half of the old value folds down over the bottom; the new bottom half follows it
      put(st, 't', v); put(sb, 'b', old); put(ft, 't', old); put(fb, 'b', v);
      show(ft.d, true); show(fb.d, false);
      const a = ft.d.animate([{ transform: 'rotateX(0deg)' }, { transform: 'rotateX(-90deg)' }],
                             { duration: 200, easing: 'ease-in', fill: 'forwards' });
      a.onfinish = () => {
        show(ft.d, false); a.cancel(); show(fb.d, true);
        const b2 = fb.d.animate([{ transform: 'rotateX(90deg)' }, { transform: 'rotateX(0deg)' }], { duration: 200, easing: 'ease-out' });
        b2.onfinish = () => { put(sb, 'b', v); show(fb.d, false); };
      };
    },
  };
}
// round dial: 48 ticks (every 6th longer) in the level colour, name and value inside
function dial(parent, x, y, size) {
  const d = el('div', 'sv-dial', parent, { left: px(x), top: px(y), width: px(size), height: px(size) });
  const r = size / 2;
  let lines = '';
  for (let i = 0; i < 48; i++) {
    const a = i / 48 * Math.PI * 2, l = i % 6 ? 9 : 13, c = Math.cos(a), sn = Math.sin(a);
    lines += `<line x1="${(r + c * (r - 2)).toFixed(1)}" y1="${(r + sn * (r - 2)).toFixed(1)}" ` +
             `x2="${(r + c * (r - 2 - l)).toFixed(1)}" y2="${(r + sn * (r - 2 - l)).toFixed(1)}"/>`;
  }
  d.innerHTML = `<svg width="${size}" height="${size}" stroke="currentColor" stroke-width="2" stroke-linecap="round">${lines}</svg>`;
  const svg = d.firstChild, c = el('div', 'c', d), n = el('div', 'n', c), v = el('div', 'v', c);
  return { set(name, val, color) { setText(n, name); setText(v, val); setColor(svg, color); } };
}
function startOverlays() {
  // screen saver: flip clock with an optional row of reading dials (setting saver_style: clock | readings)
  const sv = el('div', null, app); sv.id = 'saver';
  const fl = el('div', 'svm', sv);
  const date = flipCard(fl, 'small', 30, 30, 145, 145);
  const month = flipCard(fl, 'small', 545, 30, 145, 145);
  const top = [S.temp, S.humi].map((s, i) => {
    const d = el('div', 'sv-num', fl, { left: px(215 + i * 150), top: '48px', width: '140px' });
    return [s, el('div', 'n', d), el('div', 'v', d)];
  });
  const hh = flipCard(fl, 'big', 30, 205, 320, 310), mm = flipCard(fl, 'big', 370, 205, 320, 310);
  const row = el('div', null, fl);
  const dials = [S.co2, S.pm25, S.pm10, S.tvoc, S.noise].map((s, i) => [s, dial(row, 34 + i * 132, 553, 124)]);
  SAVER.el = sv;
  const DAYS = ['Sun', 'Mon', 'Tue', 'Wed', 'Thu', 'Fri', 'Sat'];
  const MON = ['Jan', 'Feb', 'Mar', 'Apr', 'May', 'Jun', 'Jul', 'Aug', 'Sep', 'Oct', 'Nov', 'Dec'];
  const modes = { analog: buildAnalog(sv), night: buildNight(sv), glow: buildGlow(sv) };
  let layout = '', mode = '';
  SAVER.draw = animate => {
    const st = modes[SET.saver_style] ? SET.saver_style : 'flip';
    if (st !== mode || animate === false) {     // style changed, or the saver was just shown
      mode = st; animate = false;
      show(fl, st === 'flip');
      for (const k in modes) show(modes[k].el, k === st);
      if (modes[st]) modes[st].start();
    }
    if (modes[st]) return modes[st].draw();
    const d = localNow(), h = d.getUTCHours();
    const withRd = SET.saver_style !== 'clock';
    if (layout !== SET.saver_style) {          // clock only: taller cards where the dials were
      layout = SET.saver_style;
      show(row, withRd);
      [hh, mm].forEach(c => c.resize(withRd ? 205 : 215, withRd ? 310 : 475));
      animate = false;
    }
    hh.set(use24() ? String(h).padStart(2, '0') : String(h % 12 || 12), animate);
    mm.set(String(d.getUTCMinutes()).padStart(2, '0'), animate);
    date.set([DAYS[d.getUTCDay()], String(d.getUTCDate())], animate);
    month.set([MON[d.getUTCMonth()], String(d.getUTCFullYear())], animate);
    top.forEach(([s, n, v]) => { setText(n, sName(s)); setText(v, txt(s)); setColor(v, bright(col(s))); });
    if (withRd) dials.forEach(([s, g]) => g.set(sName(s), txt(s), bright(col(s))));
  };
  clocks.push(() => { if (SAVER.on) SAVER.draw(true); });
  // any touch: count as activity; while the saver is up, the touch only wakes the screen
  const eat = e => { if (SAVER.eat) { e.preventDefault(); e.stopPropagation(); } };
  document.addEventListener('touchstart', e => {
    // locked with the top button: the screen is off and touches do nothing until the next press
    if (NOW && NOW.locked) { SAVER.eat = true; SAVER.eatClick = Date.now() + 600; eat(e); return; }
    SAVER.last = Date.now();
    if (NOW && NOW.screen_off && !SAVER.dark) {        // switched off from Home Assistant
      NOW.screen_off = 0; get('api/screen?off=0');
      SAVER.eat = true; SAVER.eatClick = Date.now() + 600;
    }
    if (SAVER.on) { SAVER.eat = true; SAVER.eatClick = Date.now() + 600; saverHide(); }
    eat(e);
  }, { capture: true, passive: false });
  document.addEventListener('touchmove', eat, { capture: true, passive: false });
  document.addEventListener('touchend', e => { eat(e); SAVER.eat = false; }, { capture: true, passive: false });
  document.addEventListener('click', e => { if (Date.now() < SAVER.eatClick) { e.preventDefault(); e.stopPropagation(); } }, true);
  setInterval(saverTick, 5000);
  bind(n => { if (n.ota && !OTAUI.on) otaScreen(); });     // an update is installing: the update screen

  // commands from Home Assistant (MQTT): screen saver on/off, messages on the screen
  let cmdId = NOW ? NOW.cmd.id : 0, msgId = NOW ? NOW.msg.id : 0;
  bind(n => {
    if (n.cmd && n.cmd.id !== cmdId) {
      cmdId = n.cmd.id;
      if (n.cmd.saver === 1) saverShow(); else if (n.cmd.saver === 0) { saverHide(); SAVER.last = Date.now(); }
    }
    if (n.msg && n.msg.id !== msgId) {
      msgId = n.msg.id;
      if (n.msg.text) { saverHide(); SAVER.last = Date.now(); haMessage(n.msg.text); }
    }
  });

}
function saverTick() {
  if (!SET) return;
  if (OTAUI.on) { SAVER.last = Date.now(); return; }      // no saver over the update screen
  const mins = +SET.saver;
  const dark = NOW && NOW.lux >= 0 && NOW.lux < 3;
  if (SAVER.on) {
    // follow the room light
    if (on1('night_off') && dark && !SAVER.dark) { SAVER.dark = true; get('api/screen?off=1'); }
    else if (SAVER.dark && NOW && NOW.lux > 8) { SAVER.dark = false; get('api/screen?off=0'); }
    return;
  }
  if (!mins) return;
  if (Date.now() - SAVER.last >= mins * 60000) saverShow(false);
}
function saverShow() {
  if (OTAUI.on) return;
  SAVER.draw(false);
  SAVER.on = true;
  wxHold(true);                                    // no weather effects under the saver
  get('api/ui/saver?on=1').catch(() => {});
  SAVER.el.classList.add('on');
  saverTick();
}
function saverHide() {
  if (!SAVER.on) return;
  SAVER.on = false;
  wxHold(false); wxVisible(HOME_PAGE === 'weather');
  get('api/ui/saver?on=0').catch(() => {});
  SAVER.el.classList.remove('on');
  if (SAVER.dark) { SAVER.dark = false; get('api/screen?off=0'); }
}
// a message from Home Assistant: a card over everything until tapped
function haMessage(text) {
  document.querySelectorAll('.hamsg').forEach(m => m.remove());
  const m = el('div', 'modal hamsg', app);
  const card = el('div', 'msgcard', m);
  el('div', 'ic', card, null, SI.home);
  el('div', 'mt', card, null, text);
  const t = el('div', 'mtime', card, null, hm(localNow()));
  button(card, 'OK', 'blue', () => m.remove());
  void t;
}
// ---------- update screen ----------
// Over everything from Install until the restart: one progress ring for the whole update
// (download, check, install; qpam-ota reports bytes per stage), then a short countdown to the
// restart. The countdown runs only after an install seen here, never for an old "ready".
const OTAUI = { on: false };
const OTA_BANDS = { net: { downloading: [0, .6], verifying: [.6, .7], installing: [.7, 1] },
                    local: { downloading: [0, 0], verifying: [0, .15], installing: [.15, 1] } };
const OTA_STEPS = { net: [['downloading', 'Download'], ['verifying', 'Check'], ['installing', 'Install']],
                    local: [['verifying', 'Check'], ['installing', 'Install']] };
function otaScreen() {
  if (OTAUI.on) return;
  OTAUI.on = true;
  saverHide(); SAVER.last = Date.now();
  document.querySelectorAll('.modal').forEach(m => m.remove());
  const m = el('div', 'otaui', app);
  const title = el('div', 'ot-t', m, null, 'Updating');
  const sub = el('div', 'ot-s', m, null, '');
  const NS = 'http://www.w3.org/2000/svg', R = 142, C = 2 * Math.PI * R;
  const box = el('div', 'ot-ring', m);
  const svg = document.createElementNS(NS, 'svg');
  svg.setAttribute('width', 320); svg.setAttribute('height', 320); svg.setAttribute('viewBox', '0 0 320 320');
  const circ = (cls) => { const c = document.createElementNS(NS, 'circle');
    c.setAttribute('cx', 160); c.setAttribute('cy', 160); c.setAttribute('r', R); c.setAttribute('class', cls); svg.appendChild(c); return c; };
  circ('trk');
  const bar = circ('bar');
  bar.style.strokeDasharray = `${C} ${C}`; bar.style.strokeDashoffset = C;
  box.appendChild(svg);
  const spin = el('div', 'ot-spin', box);                  // a slow comet on the track: alive even when bytes stall
  const mid = el('div', 'ot-mid', box);
  const pct = el('span', 'ot-pct', mid, null, '0');
  const pcs = el('span', 'ot-pcs', mid, null, '%');
  const ico = el('span', 'ot-ico ic off', mid, null, '');
  const stage = el('div', 'ot-g', m, null, 'Preparing…');
  const steps = el('div', 'ot-steps', m);
  const note = el('div', 'ot-n', m, null, 'Keep the Panel plugged in. It goes on running this version until it restarts.');
  const acts = el('div', 'ot-a off', m);
  let frac = 0, src = 'net', done = false, timer = 0, count = 0, stepEls = null;
  const close = () => { clearInterval(t); clearInterval(timer); OTAUI.on = false; SAVER.last = Date.now();
    m.animate([{ opacity: 1 }, { opacity: 0 }], { duration: 250 }).onfinish = () => m.remove(); };
  const restart = () => { clearInterval(timer); show(acts, false); setText(stage, 'Restarting…'); get('api/ota/restart'); };
  const mb = v => Math.round(v / 1e6);
  function setFrac(f) {
    frac = Math.max(frac, Math.min(1, f));
    bar.style.strokeDashoffset = C * (1 - frac);
    setText(pct, String(Math.floor(frac * 100)));
  }
  function drawSteps(st) {
    if (!stepEls) { stepEls = OTA_STEPS[src].map(([k, label]) => [k, el('span', null, steps, null, label)]); }
    const order = OTA_STEPS[src].map(x => x[0]), i = order.indexOf(st);
    stepEls.forEach(([k, e], j) => { e.className = j < i ? 'past' : j === i ? 'now' : ''; });
  }
  function finish(ok, o) {
    done = true;
    m.classList.add(ok ? 'ok' : 'bad');
    spin.remove(); show(pct, false); show(pcs, false); show(ico, true); show(steps, false);
    setText(ico, ok ? '\ue5ca' : '\ue5cd');
    acts.textContent = ''; show(acts, true);
    if (ok) {
      setFrac(1);
      setText(title, 'Update installed');
      setText(note, 'The new version starts after the restart. If it does not start properly, the Panel goes back to ' +
                    (o.cur || 'this version') + '.');
      button(acts, 'Later', null, close);
      button(acts, 'Restart now', 'blue', restart);
      count = 10;
      const tick = () => { if (count <= 0) { restart(); return; } setText(stage, `Restarting in ${count} s`); count--; };
      tick(); timer = setInterval(tick, 1000);
    } else {
      setText(title, 'Update failed');
      setText(stage, o.msg || 'The update stopped');
      setText(note, `Nothing was changed: the Panel stays on ${o.cur || 'this version'}.`);
      button(acts, 'OK', 'blue', close);
    }
  }
  function draw(o) {
    if (done || !o) return;
    if (o.src) src = o.src;
    if (o.new) setText(sub, `Version ${o.new}`);
    const st = o.state;
    if (st === 'ready') { finish(true, o); return; }
    if (st === 'error') { finish(false, o); return; }
    if (!OTA_BANDS.net[st] && st !== 'preparing') return;   // idle/checking right after the tap
    if (st !== 'preparing' && !o.alive) { finish(false, Object.assign({}, o, { msg: 'The update stopped unexpectedly' })); return; }
    drawSteps(st);
    const band = OTA_BANDS[src][st];
    const f = o.total > 0 ? Math.min(1, (o.got || 0) / o.total) : 0;
    if (band) setFrac(band[0] + (band[1] - band[0]) * f);
    setText(stage, st === 'preparing' ? 'Preparing…' :
      st === 'downloading' ? `Downloading · ${mb(o.got || 0)} of ${mb(o.total)} MB` :
      st === 'verifying' ? 'Checking the download' : 'Installing');
  }
  const poll = () => get('api/ota/status').then(draw).catch(() => {});
  const t = setInterval(poll, 1000);
  poll();
  m.animate([{ opacity: 0 }, { opacity: 1 }], { duration: 300, easing: 'ease-out' });
  void pcs;
}

// top button, unlocking: back to the air page with the screen on (locking needs nothing here)
function onHomeKey() {
  document.querySelectorAll('.modal').forEach(m => m.remove());
  saverHide();
  SAVER.last = Date.now();
  goHomePage();
}

// ---------- more screen savers ----------
const SAVER_STYLES = [
  ['clock', 'Flip clock', 'Big flip clock with date, temperature and humidity'],
  ['readings', 'Flip clock with readings', 'Adds dials for CO₂, PM2.5, PM10, eTVOC and noise'],
  ['analog', 'Analog clock', 'Watch face with a sweeping second hand in the air-quality colour'],
  ['night', 'Night', 'Dim drifting clock and an air-quality dot, for dark rooms'],
  ['glow', 'Air glow', 'Slow colour glow that follows the air quality'],
];
const DAY3 = ['Sun', 'Mon', 'Tue', 'Wed', 'Thu', 'Fri', 'Sat'];
const MON3 = ['Jan', 'Feb', 'Mar', 'Apr', 'May', 'Jun', 'Jul', 'Aug', 'Sep', 'Oct', 'Nov', 'Dec'];
// level colours at full brightness (same hue): the dim ones vanish on a black saver
function bright(hex) {
  const n = parseInt((hex || '#808080').slice(1), 16), r = n >> 16, g = (n >> 8) & 255, b = n & 255, m = Math.max(r, g, b, 1);
  const f = 255 / m;
  return '#' + [r, g, b].map(v => Math.round(v * f).toString(16).padStart(2, '0')).join('');
}
// worst of CO₂ / PM2.5 / PM10 / eTVOC by band index: { sev, color, text }
function airVerdict() {
  let best = { sev: -1 };
  for (const s of [S.co2, S.pm25, S.pm10, S.tvoc]) {
    const r = NOW && NOW.s[s];
    if (!r || !r.ok) continue;
    const sev = META.sensors[s].bands.findIndex(b => b.name === r.lv);
    if (sev > best.sev) best = { sev, s, color: bright(r.c), lv: r.lv };
  }
  if (best.sev < 0) return { sev: 0, color: '#808080', text: 'Measuring the air…' };
  if (best.sev === 0) return { sev: 0, color: best.color, text: 'Air is fresh' };
  return { sev: best.sev, color: best.color, text: `${META.sensors[best.s].name} ${best.lv.toLowerCase()}` };
}
function buildAnalog(sv) {
  const m = el('div', 'svm an', sv);
  const R = 255, cx = 360, cy = 320;
  let t = '';
  for (let i = 0; i < 60; i++) {
    const a = i / 60 * Math.PI * 2, big = i % 5 === 0, c = Math.sin(a), k = -Math.cos(a);
    const r1 = R - 6, r2 = R - (big ? 34 : 16);
    t += `<line x1="${(R + c * r1).toFixed(1)}" y1="${(R + k * r1).toFixed(1)}" x2="${(R + c * r2).toFixed(1)}" ` +
         `y2="${(R + k * r2).toFixed(1)}" stroke="${big ? '#e8e8e8' : '#4a4a4a'}" stroke-width="${big ? 6 : 2}" stroke-linecap="round"/>`;
  }
  const face = el('div', 'abs', m, { left: px(cx - R), top: px(cy - R), width: px(2 * R), height: px(2 * R) });
  face.innerHTML = `<svg width="${2 * R}" height="${2 * R}"><circle cx="${R}" cy="${R}" r="${R - 1}" fill="#101010"/>${t}</svg>`;
  const win = el('div', 'an-date', m, { left: px(cx + 92), top: px(cy - 24) });
  const hand = (w, len, tail, color, cls) => el('div', 'an-hand ' + (cls || ''), m, {
    left: px(cx - w / 2), top: px(cy - len), width: px(w), height: px(len + tail), background: color,
    borderRadius: px(w / 2), transformOrigin: `50% ${len}px` });
  const hh = hand(14, 150, 22, '#f2f2f2'), mh = hand(9, 228, 26, '#f2f2f2'), sh = hand(3, 240, 44, '#22dd66', 'sec');
  el('div', 'abs', m, { left: px(cx - 13), top: px(cy - 13), width: '26px', height: '26px', borderRadius: '13px', background: '#f2f2f2' });
  const dot = el('div', 'abs', m, { left: px(cx - 5), top: px(cy - 5), width: '10px', height: '10px', borderRadius: '5px' });
  const rd = el('div', 'an-rd', m);
  const items = [S.temp, S.humi, S.co2].map(s => [s, el('span', null, rd)]);
  return {
    el: m,
    start() {   // second hand: one CSS rotation a minute, phased to the current second
      const d = new Date(), sec = d.getSeconds() + d.getMilliseconds() / 1000;
      sh.style.animation = 'none'; void sh.offsetWidth;
      sh.style.animation = `an-spin 60s linear ${(-sec).toFixed(2)}s infinite`;
      this.draw();
    },
    draw() {
      const d = localNow(), h = d.getUTCHours(), mi = d.getUTCMinutes(), s = d.getUTCSeconds();
      hh.style.transform = `rotate(${((h % 12) + mi / 60) * 30}deg)`;
      mh.style.transform = `rotate(${(mi + s / 60) * 6}deg)`;
      setText(win, `${DAY3[d.getUTCDay()]} ${d.getUTCDate()}`);
      const v = airVerdict();
      setBg(sh, v.color); setBg(dot, v.color);
      items.forEach(([s2, e]) => { setText(e, txt(s2) + (s2 === S.temp ? '\u00b0' : ' ' + sUnit(s2))); setColor(e, bright(col(s2))); });
    },
  };
}
function buildNight(sv) {
  const m = el('div', 'svm night', sv);
  const box = el('div', 'nbox', m);
  const tm = el('div', 'nt', box), sub = el('div', 'ns', box);
  const dot = el('i', null, sub), tx = el('span', null, sub);
  let moved = 0;
  const move = () => {
    moved = Date.now();
    const x = Math.round(Math.random() * Math.max(0, 720 - box.offsetWidth));
    const y = Math.round(60 + Math.random() * Math.max(0, 600 - box.offsetHeight));
    box.style.transform = `translate3d(${x}px,${y}px,0)`;
  };
  return {
    el: m,
    start() { this.draw(); box.style.transition = 'none'; move(); void box.offsetWidth; box.style.transition = ''; },
    draw() {
      const d = localNow();
      setText(tm, hm(d, false));
      const v = airVerdict();
      setBg(dot, v.color);
      setText(tx, `${DAY3[d.getUTCDay()]} ${d.getUTCDate()} ${MON3[d.getUTCMonth()]} · ${txt(S.temp)}`);
      if (Date.now() - moved > 60000) move();
    },
  };
}
function buildGlow(sv) {
  const m = el('div', 'svm glow', sv);
  [0, 1, 2].forEach(i => el('i', 'gb g' + i, m));
  const c = el('div', 'gc', m);
  const tm = el('div', 'gt', c), vt = el('div', 'gv', c), rd = el('div', 'gr', c);
  const items = [S.co2, S.pm25, S.temp, S.humi].map(s => [s, el('span', null, rd)]);
  return {
    el: m,
    start() { this.draw(); },
    draw() {
      const d = localNow();
      setText(tm, hm(d, false));
      const v = airVerdict();
      if (m._c !== v.color) { m._c = v.color; m.style.setProperty('--g', v.color); }
      setText(vt, v.text);
      items.forEach(([s, e]) => setText(e, `${sName(s)} ${txt(s)}`));
    },
  };
}
