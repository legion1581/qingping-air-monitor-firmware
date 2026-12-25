'use strict';
// Recovery menu: shown instead of the home pages when the monitor booted its recovery
// partition (factory firmware), either on request (Settings → Developer → Restart into
// recovery) or because U-Boot found no system that can start. Data: /api/recovery/*
// (qpam-recovery). Reuses the Wi-Fi page, keyboard, updater and reset pages.

let RECOVERY = null;     // /api/recovery/state while in recovery, else null

const RI = { heal: '', play: '', replay: '', upd: '', reset: '', log: '',
             usb: '', power: '', wifi: '', ok: '', bad: '', none: '' };
const RCOL = { ok: '#2fbf71', bad: '#ff5a5f', off: '#5c5c66' };

function recSlotText(r, s) {
  const ab = r.ab && r.ab[s], v = r.ver && r.ver[s];
  if (!v) return { sub: 'Empty or damaged', col: RCOL.off, ic: RI.none, can: false };
  if (!ab || !ab.bootable) return { sub: `${v} · did not start`, col: RCOL.bad, ic: RI.bad, can: true };
  if (ab.successful) return { sub: `${v} · working`, col: RCOL.ok, ic: RI.ok, can: true };
  return { sub: `${v} · not started yet`, col: COL.blue, ic: RI.play, can: true };
}

function buildRecovery(r) {
  RECOVERY = r;
  const scr = el('div', 'screen sub rec', app);
  el('div', 't ic', scr, { left: '40px', top: '36px', fontSize: '46px', color: '#f0a020' }, RI.heal);
  T(scr, 104, 42, 30, 'Recovery', { cls: 'title' }).style.left = '104px';
  const body = el('div', 'body', scr);
  const sc = el('div', 'abs scroller-y', body, { left: 0, top: 0, width: '720px', height: '620px' });
  const flow = el('div', 'flow', sc);
  stack.push(scr);

  const why = el('div', 'rwhy', flow);
  const whyT = el('div', null, why), whyS = el('small', null, why);

  const cs = secCard(flow, 'Installed systems');
  const rowA = sRow(cs, { icon: RI.ok, color: RCOL.off, label: 'System A', sub: '', chev: 1, onTap: () => trySlot('a') });
  const rowB = sRow(cs, { icon: RI.ok, color: RCOL.off, label: 'System B', sub: '', chev: 1, onTap: () => trySlot('b') });
  const boot = button(flow, 'Restart into the system', 'blue', () => {
    if (!anyBoot()) return;
    confirmBox('Restart?', 'The monitor starts the working system again.', 'Restart', false,
      () => { toast(scr, 'Restarting…', true); get('api/recovery/do?a=boot'); });
  });
  boot.style.marginTop = '18px';

  const cr = secCard(flow, 'Repair');
  const wifi = sRow(cr, { icon: RI.wifi, color: COL.blue, label: 'Wi-Fi', value: '…', chev: 1, onTap: () => wifiPage() });
  sRow(cr, { icon: RI.upd, color: COL.air, label: 'Install the latest version', sub: 'From the internet, into a free system slot',
             chev: 1, onTap: () => updatePage() });
  sRow(cr, { icon: RI.reset, color: COL.sound, label: 'Reset', sub: 'Erase data, or go back to the factory firmware',
             chev: 1, onTap: () => resetPage() });
  const logRow = sRow(cr, { icon: RI.log, color: COL.sys, label: 'Boot log', sub: 'Why the last start failed', chev: 1,
                            onTap: () => logPage() });

  const cx = secCard(flow, 'Monitor');
  sRow(cx, { icon: RI.usb, color: COL.sys, label: 'USB flashing mode', sub: 'For a full update from a computer', chev: 1,
             onTap: () => confirmBox('USB flashing mode?', 'The monitor restarts into the Rockchip loader for upgrade_tool. ' +
               'Flash it from a computer, or hold the top button to leave.', 'Restart', true,
               () => { toast(scr, 'Restarting…', true); get('api/system?do=loader'); }) });
  sRow(cx, { icon: RI.power, color: COL.sys, label: 'Power off', chev: 1, onTap: () => confirmBox('Power off?',
             'With USB power connected the monitor may start again on its own.', 'Power off', true,
             () => { toast(scr, 'Powering off…', true); get('api/recovery/do?a=poweroff'); }) });
  const foot = note(flow, '');

  const anyBoot = () => !!(RECOVERY.ab && ((RECOVERY.ab.a || {}).bootable || (RECOVERY.ab.b || {}).bootable));
  function trySlot(s) {
    const t = recSlotText(RECOVERY, s);
    if (!t.can) { toast(scr, `System ${s.toUpperCase()} is empty`, ICW.err, 2200); return; }
    confirmBox(`Start system ${s.toUpperCase()}?`, `The monitor restarts into system ${s.toUpperCase()} (${RECOVERY.ver[s]}) ` +
      'for one try. If it does not start, it comes back here or to the other system.', 'Start', false,
      () => { toast(scr, 'Restarting…', true); get(`api/recovery/do?a=try&s=${s}`); });
  }
  function draw() {
    const R = RECOVERY;
    if (R.reason === 'noslot') {
      setText(whyT, 'No system could start');
      setText(whyS, 'The monitor tried both installed systems and started its recovery instead. ' +
                    'Check the boot log, install the latest version, or reset to the factory firmware.');
      why.classList.add('bad');
    } else {
      setText(whyT, 'Started on request');
      setText(whyS, 'The installed systems were not changed. Restart to go back to the working one.');
      why.classList.remove('bad');
    }
    [['a', rowA], ['b', rowB]].forEach(([s, row]) => {
      const t = recSlotText(R, s);
      row.setSub(t.sub);
      const ico = row.r.querySelector('.ico');
      ico.textContent = t.ic; ico.style.background = t.col;
    });
    boot.classList.toggle('dis', !anyBoot());
    logRow.r.classList.toggle('dis', !R.log);
    logRow.setSub(!R.log ? 'Empty' : R.reason === 'noslot' ? 'Why the last start failed' : 'The last start before recovery');
    setText(foot, `Factory firmware ${R.factory || 'missing'} · kept in its own part of the storage, ` +
                  'written only by a USB update.');
  }
  function poll() {
    get('api/recovery/state').then(s => { RECOVERY = s; draw(); }).catch(() => {});
    get('api/wifi/status').then(st => wifi.set(wifiLabel(st))).catch(() => {});
  }
  draw(); poll();
  setInterval(() => { if (stack.length === 1) poll(); }, 5000);
}

function logPage() {
  const { scr, body } = subPage('Boot log', ICW.refresh, () => load());
  const sc = el('div', 'abs scroller-y', body, { left: 0, top: 0, width: '720px', height: '620px' });
  const pre = el('pre', 'rlog', sc, null, 'Loading…');
  function load() {
    get('api/recovery/log').then(r => {
      // parts start with "=== <name>": the initramfs log (short, kept whole), dmesg and
      // Debian's journal (only their ends: that is where a failed start stops)
      const parts = (r.text || '').split(/^(?==== )/m).filter(p => p.trim() && !/^=== END/.test(p));
      const keep = { 'qpam-boot': 1e9, 'dmesg': 80, 'qpam-debian': 200 };
      const out = parts.map(p => {
        const lines = p.replace(/\n=== END[\s\S]*$/, '').trimEnd().split('\n');
        const head = lines.shift(), name = (head.match(/^=== (\S+)/) || [])[1] || '';
        const n = keep[name] || 100;
        const cut = lines.length > n ? [`… ${lines.length - n} earlier lines not shown`] : [];
        return [head].concat(cut, lines.slice(-n)).join('\n');
      });
      setText(pre, out.join('\n\n') || 'The log is empty.');
      sc.scrollTop = 0;
    }).catch(() => setText(pre, 'Could not read the log.'));
  }
  load();
  push(scr);
}
