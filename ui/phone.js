'use strict';
// SIP phone: the Phone home page (Recents, Contacts, Keypad; only while the phone is on),
// Settings -> Phone, and the call screen over everything.
// airsvc phone.inc.c drives baresip; call state comes with every /api/now as NOW.phone.

const PH = { contacts: [], hist: [] };
const PIC = { call: '\ue0b0', end: '\ue0b1', mic: '\ue029', micOff: '\ue02b', pad: '\ue0bc', del: '\ue14a',
              inc: '\ue0b5', out: '\ue0b2', missed: '\ue0b4', add: '\ue7fe', edit: '\ue3c9' };
const mmss = s => `${Math.floor(s / 60)}:${String(s % 60).padStart(2, '0')}`;

function phoneStatus() {
  const p = NOW && NOW.phone;
  if (!SET || SET.phone !== '1') return 'Off';
  return p ? p.reg : '…';
}
function phoneReady(scr) {
  if (NOW && NOW.phone && NOW.phone.reg === 'Registered') return true;
  toast(scr, 'The phone line is not ready', ICW.err, 2200);
  return false;
}
function phoneDial(num, scr) {
  if (!num || !phoneReady(scr)) return;
  get('api/phone/dial?n=' + enc(num));
}
const phoneContactFor = num => PH.contacts.find(c => c.num === num);
function phoneName(num, sipName) {
  const c = phoneContactFor(num);
  if (c) return c.name;
  if (!num || num === 'anonymous') return 'Unknown';
  return sipName && sipName !== 'Anonymous' ? sipName : num;
}
function phoneLoadContacts() {
  return get('api/phone/contacts').then(l => { PH.contacts = l.sort((a, b) => a.name.localeCompare(b.name)); return l; })
    .catch(() => PH.contacts);
}
// contact editor: new (c = { num }) or existing (c = { id, name, num })
function contactEdit(c, done) {
  const isNew = c.id === undefined;
  const save = (name, num) => get(`api/phone/contact/set?id=${isNew ? -1 : c.id}&name=${enc(name)}&num=${enc(num)}`)
    .then(r => phoneLoadContacts().then(() => { if (done) done(); return r; }));
  const badNum = t => /[\s;<>"\\]/.test(t);
  if (isNew) {
    const depth = stack.length - 1;
    const askNum = name => textEntry({ title: 'New contact', hint: 'Number or extension', value: c.num || '', num: true,
                                       min: 1, max: 60, go: 'Save' }, (num, scr) => {
      if (badNum(num)) { toast(scr, 'No spaces, quotes or ; < >', ICW.err, 2200); return; }
      save(name, num).then(r => { if (!r.ok) { toast(scr, 'Could not save', ICW.err, 2000); return; } popTo(depth); });
    });
    textEntry({ title: 'New contact', hint: 'Name', min: 1, max: 60, go: 'Next' }, name => askNum(name));
    return;
  }
  const { scr, flow } = sPage('Contact');
  const card = secCard(flow);
  card.style.marginTop = '10px';
  const nm = sRow(card, { label: 'Name', value: c.name, chev: 1, onTap: () =>
    textEntry({ title: 'Name', hint: 'Name', value: c.name, min: 1, max: 60, go: 'Save' }, t => {
      save(t, c.num).then(() => { c.name = t; nm.set(t); pop(); });
    }) });
  const nb = sRow(card, { label: 'Number', value: c.num, chev: 1, onTap: () =>
    textEntry({ title: 'Number', hint: 'Number or extension', value: c.num, num: true, min: 1, max: 60, go: 'Save' }, (t, s2) => {
      if (badNum(t)) { toast(s2, 'No spaces, quotes or ; < >', ICW.err, 2200); return; }
      save(c.name, t).then(() => { c.num = t; nb.set(t); pop(); });
    }) });
  button(flow, 'Call', 'blue', () => phoneDial(c.num, scr));
  button(flow, 'Delete contact', 'red', () => confirmBox('Delete contact?', `${c.name} is removed from Contacts.`, 'Delete', true,
    () => get(`api/phone/contact/set?id=${c.id}&name=&num=`).then(() => phoneLoadContacts()).then(() => { if (done) done(); pop(); })));
  push(scr);
}

// ---------- the Phone home page ----------
function buildPhone() {
  const page = el('div', 'page phpage');
  const seg = el('div', 'phseg', page);
  const tabs = {}, panes = {};
  let tab = 'keypad';
  [['keypad', 'Keypad'], ['recents', 'Recents'], ['contacts', 'Contacts']].forEach(([k, l]) => {
    tabs[k] = tap(el('div', 'phtab', seg, null, l), () => setTab(k));
    panes[k] = el('div', 'phpane', page);
  });
  const badge = el('b', 'phbadge', tabs.recents);
  const seen = () => { if (NOW && NOW.phone && NOW.phone.missed) get('api/phone/seen'); };
  function setTab(k) {
    tab = k;
    for (const x in tabs) { tabs[x].classList.toggle('on', x === k); show(panes[x], x === k); }
    if (k === 'recents') { loadHist(); seen(); }
    if (k === 'contacts') phoneLoadContacts().then(drawContacts);
  }

  // recents
  const rList = el('div', 'abs scroller-y phlist', panes.recents);
  function when(t) {
    const d = new Date(t * 1000 + (NOW && NOW.tzoff ? NOW.tzoff : 0) * 1000), now = localNow();
    const dd = Math.floor(now.getTime() / 864e5) - Math.floor(d.getTime() / 864e5);
    if (dd === 0) return hm(d);
    if (dd === 1) return 'Yesterday';
    if (dd < 7) return ['Sun', 'Mon', 'Tue', 'Wed', 'Thu', 'Fri', 'Sat'][d.getUTCDay()];
    return `${d.getUTCMonth() + 1}/${d.getUTCDate()}`;
  }
  function drawHist() {
    rList.textContent = '';
    if (!PH.hist.length) { el('div', 'phempty', rList, null, 'No calls yet'); return; }
    const bar = el('div', 'phbar', rList);
    tap(el('div', 'phlink', bar, null, 'Clear'), () => confirmBox('Clear the call history?', 'All recent calls are removed.',
      'Clear', true, () => get('api/phone/history/clear').then(() => { PH.hist = []; drawHist(); })));
    const card = el('div', 'card2', rList);
    PH.hist.slice().reverse().forEach(h => {
      const r = el('div', 'r2 phli', card);
      const miss = h.kind === 'missed';
      el('div', 'ic phdir' + (miss ? ' miss' : ''), r, null, h.kind === 'out' ? PIC.out : miss ? PIC.missed : PIC.inc);
      const lab = el('div', 'lab', r, miss ? { color: '#ff5a5f' } : null, phoneName(h.peer, h.name));
      if (lab.textContent.length > 16) lab.classList.add('ell');
      const what = { out: 'Outgoing', in: 'Incoming', missed: 'Missed', declined: 'Declined' }[h.kind] || h.kind;
      el('small', null, lab, null, h.dur ? `${what} · ${mmss(h.dur)}` : what);
      el('div', 'val', r, null, when(h.t));
      if (h.peer && h.peer !== 'anonymous' && !phoneContactFor(h.peer))
        tap(el('div', 'ic phact', r, null, PIC.add), () => contactEdit({ num: h.peer }, drawAll));
      tap(r, () => phoneDial(h.peer === 'anonymous' ? '' : h.peer, stack[stack.length - 1]));
    });
    el('div', null, rList, { height: '30px' });
  }
  function loadHist() { return get('api/phone/history').then(l => { PH.hist = l; drawHist(); }).catch(() => {}); }

  // contacts
  const cList = el('div', 'abs scroller-y phlist', panes.contacts);
  const col = n => ['#2f8cff', '#22b455', '#f0a020', '#e0407a', '#7e57c2', '#1fa38f', '#ff5a5f'][
    [...n].reduce((a, ch) => a + ch.charCodeAt(0), 0) % 7];
  function drawContacts() {
    cList.textContent = '';
    const bar = el('div', 'phbar', cList);
    tap(el('div', 'phlink', bar, null, '+ New contact'), () => contactEdit({}, drawAll));
    if (!PH.contacts.length) { el('div', 'phempty', cList, null, 'No contacts yet'); return; }
    const card = el('div', 'card2', cList);
    PH.contacts.forEach(c => {
      const r = el('div', 'r2 phli', card);
      el('div', 'phav', r, { background: col(c.name) }, (c.name.trim()[0] || '#').toUpperCase());
      const lab = el('div', 'lab', r, null, c.name);
      if (c.name.length > 22) lab.classList.add('ell');
      el('small', null, lab, null, c.num);
      tap(el('div', 'ic phact', r, null, PIC.edit), () => contactEdit(Object.assign({}, c), drawAll));
      tap(r, () => phoneDial(c.num, stack[stack.length - 1]));
    });
    el('div', null, cList, { height: '30px' });
  }

  // keypad
  let num = '';
  const kp = panes.keypad;
  const out = el('div', 'phnum', kp), who = el('div', 'phwho2', kp);
  const del = tap(el('div', 'phdel ic', kp, null, PIC.del), () => { num = num.slice(0, -1); drawNum(); });
  const keys = el('div', 'phkeys', kp);
  const sub = { 2: 'ABC', 3: 'DEF', 4: 'GHI', 5: 'JKL', 6: 'MNO', 7: 'PQRS', 8: 'TUV', 9: 'WXYZ', 0: '+' };
  ['1', '2', '3', '4', '5', '6', '7', '8', '9', '*', '0', '#'].forEach(k => {
    const b = el('div', 'phk', keys);
    el('div', null, b, null, k);
    el('small', null, b, null, sub[k] || '');
    tap(b, () => { if (num.length < 32) { num += k; drawNum(); } });
  });
  const call = tap(el('div', 'phcall ic', kp, null, PIC.call), () => phoneDial(num, stack[stack.length - 1]));
  const addC = tap(el('div', 'phaddc ic', kp, null, PIC.add), () => contactEdit({ num }, drawAll));
  function drawNum() {
    setText(out, num);
    const c = phoneContactFor(num);
    setText(who, c ? c.name : '');
    show(del, !!num); show(addC, !!num && !c);
    call.classList.toggle('dis', !num);
  }

  function drawAll() { drawHist(); drawContacts(); drawNum(); }
  // missed-call badge; the history reloads after every call
  let lastCall = 'idle';
  bind(n => {
    const p = n.phone;
    if (!p) return;
    setText(badge, p.missed ? String(p.missed) : '');
    show(badge, !!p.missed);
    if (lastCall !== 'idle' && p.call === 'idle') { loadHist(); if (HOME_PAGE === 'phone' && tab === 'recents') seen(); }
    lastCall = p.call;
  });
  pageShown.push(name => { if (name === 'phone' && tab === 'recents') { loadHist(); seen(); } });
  phoneLoadContacts().then(() => { drawContacts(); drawNum(); });
  setTab('keypad');
  buildCallView(page, seg, panes);
  return page;
}

// ---------- the call view: part of the Phone page, in place of the tabs while a call rings or runs ----------
// A ringing call brings the Phone page up (closing any settings page and the screen saver), like a phone.
function buildCallView(page, seg, panes) {
  const v = el('div', 'phcv', page);
  const av = el('div', 'phcav', v);
  const who = el('div', 'phcwho', v), num = el('div', 'phcnum', v), what = el('div', 'phcwhat', v);
  // DTMF key pad (menus), in place of the caller during a call
  const dtmf = el('div', 'phkeys phcdtmf', v);
  ['1', '2', '3', '4', '5', '6', '7', '8', '9', '*', '0', '#'].forEach(k =>
    tap(el('div', 'phk', dtmf, null, k), () => get('api/phone/dtmf?d=' + enc(k))));
  const btn = (cls, icon, label, fn) => {
    const b = el('div', 'phcb ' + cls, v);
    el('div', 'ic', b, null, icon);
    el('small', null, b, null, label);
    tap(b.firstChild, fn);
    return b;
  };
  const decline = btn('pdec red', PIC.end, 'Decline', () => get('api/phone/hangup'));
  const answer = btn('pans green', PIC.call, 'Answer', () => get('api/phone/answer'));
  const mute = btn('pmute grey', PIC.mic, 'Mute', () => get('api/phone/mute?on=' + (NOW.phone.muted ? 0 : 1)));
  const pad = btn('ppad grey', PIC.pad, 'Keypad', () => { padOn = !padOn; draw(NOW.phone); });
  const end = btn('pend red', PIC.end, 'End', () => get('api/phone/hangup'));
  let padOn = false, shown = false, wasLive = false;
  const col = n => ['#2f8cff', '#22b455', '#f0a020', '#e0407a', '#7e57c2', '#1fa38f', '#ff5a5f'][
    [...n].reduce((a, ch) => a + ch.charCodeAt(0), 0) % 7];
  function setShown(on) {
    if (on === shown) return;
    shown = on;
    show(v, on); show(seg, !on);
    for (const k in panes) panes[k].style.visibility = on ? 'hidden' : '';
    if (!on) padOn = false;
  }
  function draw(p) {
    const live = p.call !== 'idle';
    const name = phoneName(p.peer, p.name);
    setText(who, name);
    setText(num, name !== p.peer && p.peer && p.peer !== 'anonymous' ? p.peer : '');
    setText(av, name === 'Unknown' ? '?' : (name.trim()[0] || '#').toUpperCase());
    setBg(av, name === 'Unknown' ? '#555' : col(name));
    const t = { incoming: 'Incoming call', outgoing: 'Calling…', ringing: 'Ringing…', active: mmss(p.secs) }[p.call];
    setText(what, live ? t : p.ended);
    const ring = p.call === 'incoming', act = p.call === 'active', out = p.call === 'outgoing' || p.call === 'ringing';
    const kp = act && padOn;
    show(dtmf, kp); show(av, !kp); show(num, !kp); show(who, !kp);
    show(decline, ring); show(answer, ring);
    show(mute, act); show(pad, act);
    show(end, act || out);
    mute.classList.toggle('on', !!p.muted);
    setText(mute.firstChild, p.muted ? PIC.micOff : PIC.mic);
    pad.classList.toggle('on', kp);
  }
  show(v, false);
  bind(n => {
    const p = n.phone;
    if (!p) return;
    const live = p.call !== 'idle';
    if (live && !wasLive) {                  // a call starts: the Phone page comes up
      saverHide(); SAVER.last = Date.now();
      setTimeout(() => goHomePage('phone'), 0);   // (also when the UI starts mid-call, before the pager exists)
    }
    wasLive = live;
    if (live) SAVER.last = Date.now();
    setShown(live || !!p.ended);
    if (shown) draw(p);
  });
}

// ---------- Settings -> Phone ----------
function phonePage() {
  const { scr, flow } = sPage('Phone');
  const c = secCard(flow);
  c.style.marginTop = '10px';
  // turning the phone on or off adds or removes the Phone page: reload the UI
  swKey(c, { label: 'Phone', sub: 'Calls over SIP, with its own home page' }, 'phone', () => reloadUi(scr));
  const c2 = secCard(flow, 'Account');
  const srv = sRow(c2, { label: 'Server', value: '', chev: 1, onTap: () => editText('SIP server', 'IP address or host name', 'sip_server',
    { min: 1, max: 80, check: t => /^[A-Za-z0-9.:-]+$/.test(t), bad: 'Use an address like 192.168.1.10' }) });
  const usr = sRow(c2, { label: 'Extension', value: '', chev: 1, onTap: () => editText('Extension', 'User name or number', 'sip_user',
    { min: 1, max: 40, check: t => !/[\s;<>"\\]/.test(t), bad: 'No spaces, quotes or ; < >' }) });
  const pw = sRow(c2, { label: 'Password', value: '', chev: 1, onTap: () => editText('SIP password', 'Leave empty for none', 'sip_pass',
    { secret: true, max: 80, check: t => !/[\s;<>"\\]/.test(t), bad: 'No spaces, quotes or ; < >' }) });
  const ans = sRow(c2, { label: 'Answer calls', value: '', chev: 1, onTap: () => choicePage('Answer calls',
    [['manual', 'Ring', 'Answer on the screen'], ['auto', 'Answer at once', 'Like an intercom']],
    SET.phone_answer, v => setSet('phone_answer', v)) });
  const rt = sRow(c2, { label: 'Ringtone', value: '', chev: 1, onTap: ringtonePage });
  const c3 = secCard(flow, 'Status');
  const stat = sRow(c3, { label: 'Line', value: '' });
  note(flow, 'Calls, contacts and the key pad are on the Phone page, before Settings. Sound goes through the ' +
             'built-in speaker and microphone, with echo cancelling, noise suppression and automatic gain.');
  function draw() {
    srv.set(SET.sip_server || 'Not set'); usr.set(SET.sip_user || 'Not set');
    pw.set(SET.sip_pass ? '••••••' : 'None');
    ans.set(SET.phone_answer === 'auto' ? 'Answer at once' : 'Ring');
    rt.set(ringName(SET.ringtone));
    stat.set(phoneStatus());
  }
  draw();
  setHooks.push(draw);
  const b = bind(draw);
  scr._dispose = () => { unbind([b]); const i = setHooks.indexOf(draw); if (i >= 0) setHooks.splice(i, 1); };
  push(scr);
}

// ---------- Settings -> Phone -> Ringtone: tap to hear it and pick it ----------
const RINGTONES = [['trill', 'Classic trill'], ['pulse', 'Pulse'], ['dual', 'Dual tone'],
                   ['chime', 'Chime'], ['bell', 'Bell'], ['flutey', 'Flutey']];
function ringName(v) { const r = RINGTONES.find(x => x[0] === v); return r ? r[1] : RINGTONES[0][1]; }
function ringtonePage() {
  const { scr, flow } = sPage('Ringtone');
  const card = secCard(flow);
  card.style.marginTop = '10px';
  const cur = () => RINGTONES.some(x => x[0] === SET.ringtone) ? SET.ringtone : 'trill';
  const rows = RINGTONES.map(([v, l]) => {
    const a = sRow(card, { label: l, sub: v === 'trill' ? 'Default' : undefined, onTap: () => {
      get('api/phone/preview?t=' + v);
      if (v !== cur()) setSet('ringtone', v);
      mark(v);
    } });
    a.ck = el('div', 'ic', a.r, { fontSize: '38px', color: COL.blue }, SI.check);
    a.v = v;
    return a;
  });
  const mark = c => rows.forEach(a => show(a.ck, a.v === c));
  mark(cur());
  note(flow, 'Tap a ringtone to hear it. It plays at the volume set under Sound.');
  push(scr);
}
