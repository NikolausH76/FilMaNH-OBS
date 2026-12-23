'use strict';
// FilMaNH window: talks to the plugin through webkit.messageHandlers.filmanh; replies come back via app.reply().

const KEYS = [
  'Window.Page.Overview', 'Window.Page.Stream', 'Window.Page.Elements', 'Window.Page.YouTube',
  'Window.Connection', 'Window.Printers', 'Window.Printer.Printing', 'Window.Printer.Idle', 'Window.Printer.Offline',
  'Window.Printer.Shown', 'Window.NoPrinters', 'Window.Stream', 'Window.Stream.On', 'Window.Stream.Off',
  'Window.AutoLive.On', 'Window.AutoLive.Off', 'Window.Elements', 'Window.InScene', 'Window.NotInScene',
  'Window.AddToScene', 'Window.OwnPrinter', 'Window.OwnPrinterReset', 'Window.Setup.Title', 'Window.Setup.Text',
  'Window.Setup.Button', 'Window.Missing', 'Window.Choose', 'Window.AddFiles', 'Window.Remove', 'Window.YT.Title',
  'Window.YT.Expires', 'Window.YT.Settings', 'Window.Look', 'Window.Countdown', 'Window.Open', 'Window.Stream.Help',
  'Chat.ClientId', 'Chat.ClientSecret', 'Chat.Write', 'Chat.Login', 'Chat.Logout', 'Chat.LoginHelp', 'Chat.WriteHelp',
  'Pair.Help', 'Pair.Button', 'Unpair.Button', 'Pair.ConfirmButton', 'Pair.CancelButton', 'Pair.Running',
];
// Order of the elements on the page
const ORDER = ['kamera', 'status', 'modell', 'laufband', 'ereignisse', 'werbung', 'chat', 'musik'];

let S = {};
const t = (k, vars) => {
  let s = S[k] || k;
  for (const [n, v] of Object.entries(vars || {})) s = s.split('{' + n + '}').join(v);
  return s;
};

// ---------- Messages ----------
let nextId = 1;
const waiting = new Map();
function call(type, extra) {
  return new Promise(resolve => {
    const id = nextId++;
    waiting.set(id, resolve);
    window.webkit.messageHandlers.filmanh.postMessage(Object.assign({}, extra || {}, { t: type, id }));
  });
}

// ---------- DOM helpers ----------
function mk(tag, cls, text) {
  const e = document.createElement(tag);
  if (cls) e.className = cls;
  if (text !== undefined && text !== null) e.textContent = text;
  return e;
}
function button(label, onClick, cls) {
  const b = mk('button', cls, label);
  b.addEventListener('click', onClick);
  return b;
}
function row(label, ...controls) {
  const r = mk('div', 'row');
  const l = mk('div', 'lbl');
  if (label instanceof Node) l.append(label); else l.textContent = label || '';
  const c = mk('div', 'ctl');
  c.append(...controls);
  r.append(l, c);
  return r;
}
function dot(level) { return mk('span', 'dot ' + (['ok', 'warn', 'err'][level] || '')); }
function statusLine(text, level, okWhenZero) {
  const s = mk('div', 'status');
  s.append(mk('span', 'dot ' + (level === 2 ? 'err' : level === 1 ? 'warn' : okWhenZero ? 'ok' : '')));
  s.append(mk('span', level === 2 ? 'l2' : level === 1 ? 'l1' : '', text));
  return s;
}
function switchCtl(checked, onChange) {
  const w = mk('label', 'switch');
  const i = mk('input');
  i.type = 'checkbox';
  i.checked = !!checked;
  i.addEventListener('change', () => onChange(i.checked));
  w.append(i, mk('span'));
  return w;
}
function debounce(fn, ms) {
  let h = 0;
  return (...a) => { clearTimeout(h); h = setTimeout(() => fn(...a), ms); };
}

// OBS colors are 0xAABBGGRR
function colorToHex(v) {
  v = Number(v) >>> 0;
  const r = v & 255, g = (v >>> 8) & 255, b = (v >>> 16) & 255;
  return '#' + [r, g, b].map(x => x.toString(16).padStart(2, '0')).join('');
}
function hexToColor(hex, old) {
  const n = parseInt(hex.slice(1), 16);
  const r = (n >> 16) & 255, g = (n >> 8) & 255, b = n & 255;
  const a = old === undefined ? 255 : (Number(old) >>> 24) & 255 || 255;
  return ((a << 24) | (b << 16) | (g << 8) | r) >>> 0;
}

// ---------- Generic settings (OBS properties as JSON) ----------
function setValue(p, value) {
  p.value = value;
  return call('set', { section: p.section, key: p.key, kind: p.kind, value });
}

function control(p, ctx) {
  const k = p.kind;
  if (k === 'info') {
    const d = mk('div', 'info l' + (p.level || 0), p.label);
    return d;
  }
  if (k === 'bool') {
    return row(p.label, switchCtl(p.value, v => setValue(p, v).then(ctx.reload)));
  }
  if (k === 'int' || k === 'float') {
    const fmt = v => (k === 'float' ? Number(v).toFixed(p.step < 1 ? 1 : 0) : v) + (p.suffix || '');
    if (p.slider) {
      const r = mk('input');
      r.type = 'range'; r.min = p.min; r.max = p.max; r.step = p.step || 1; r.value = p.value;
      const val = mk('span', 'val', fmt(p.value));
      const send = debounce(v => setValue(p, v), 200);
      r.addEventListener('input', () => { val.textContent = fmt(r.value); send(Number(r.value)); });
      return row(p.label, r, val);
    }
    const n = mk('input');
    n.type = 'number'; n.min = p.min; n.max = p.max; n.step = p.step || 1; n.value = p.value;
    n.addEventListener('change', () => {
      let v = Number(n.value);
      if (Number.isNaN(v)) v = p.value;
      v = Math.min(p.max, Math.max(p.min, v));
      n.value = v;
      setValue(p, v);
    });
    const parts = [n];
    if (p.suffix) parts.push(mk('span', 'muted', p.suffix.trim()));
    return row(p.label, ...parts);
  }
  if (k === 'text') {
    if (p.sub === 'multiline') {
      const r = mk('div', 'row wide');
      const ta = mk('textarea');
      ta.value = p.value || '';
      ta.addEventListener('change', () => setValue(p, ta.value).then(ctx.reload));
      r.append(mk('div', 'lbl', p.label), ta);
      return r;
    }
    const i = mk('input');
    i.type = p.sub === 'password' ? 'password' : 'text';
    i.value = p.value || '';
    i.spellcheck = false;
    i.addEventListener('change', () => setValue(p, i.value).then(ctx.reload));
    return row(p.label, i);
  }
  if (k === 'path') {
    const shown = mk('span', 'path', p.value || '—');
    shown.title = p.value || '';
    const choose = button(t('Window.Choose'), async () => {
      const r = await call('pick', { many: false, folders: !!p.folder, filter: p.filter || '' });
      if (r.paths && r.paths.length) setValue(p, r.paths[0].path).then(ctx.reload);
    });
    const parts = [shown, choose];
    if (p.value) parts.push(button('✕', () => setValue(p, '').then(ctx.reload)));
    return row(p.label, ...parts);
  }
  if (k === 'list') {
    const sel = mk('select');
    let found = false;
    (p.items || []).forEach((it, idx) => {
      const o = mk('option', null, it.label);
      o.value = String(idx);
      o.disabled = !!it.disabled;
      if (String(it.value) === String(p.value) && !found) { o.selected = true; found = true; }
      sel.append(o);
    });
    sel.addEventListener('change', () => {
      const it = p.items[Number(sel.value)];
      setValue(p, it.value).then(ctx.reload);
    });
    return row(p.label, sel);
  }
  if (k === 'color') {
    const c = mk('input');
    c.type = 'color';
    c.value = colorToHex(p.value);
    c.addEventListener('change', () => setValue(p, hexToColor(c.value, p.value)));
    return row(p.label, c);
  }
  if (k === 'button') {
    const r = mk('div', 'row');
    r.append(button(p.label, async () => {
      await call('button', { page: ctx.page, name: p.name });
      setTimeout(ctx.reload, 400);
    }));
    return r;
  }
  if (k === 'elist') {
    const r = mk('div', 'row wide');
    r.append(mk('div', 'lbl', p.label));
    const list = mk('div', 'list');
    const items = (p.value || []).map(x => ({ value: x.value, selected: false, hidden: !!x.hidden }));
    const save = () => setValue(p, items.map(x => ({ value: x.value, selected: false, hidden: x.hidden })));
    const draw = () => {
      list.textContent = '';
      items.forEach((it, i) => {
        const line = mk('div', 'item');
        const name = mk('span', 'p', it.value.split('/').pop() || it.value);
        name.title = it.value;
        line.append(name);
        if (i > 0) line.append(button('↑', () => { items.splice(i - 1, 0, items.splice(i, 1)[0]); draw(); save(); }));
        line.append(button(t('Window.Remove'), () => { items.splice(i, 1); draw(); save(); }));
        list.append(line);
      });
      const tools = mk('div', 'tools');
      tools.append(button(t('Window.AddFiles'), async () => {
        const res = await call('pick', { many: true, folders: true, filter: p.filter || '' });
        for (const f of res.paths || []) items.push({ value: f.path, selected: false, hidden: false });
        draw(); save();
      }));
      list.append(tools);
    };
    draw();
    r.append(list);
    return r;
  }
  return null;
}

function renderProps(el, props, ctx) {
  let card = null;
  for (const p of props) {
    if (!p.visible) continue;
    if (p.kind === 'group') {
      card = null;
      const c = mk('div', 'card');
      const head = mk('div', 'sub');
      const h = mk('div', 'head', p.label);
      const body = mk('div', 'body');
      if (p.checkable) {
        h.append(switchCtl(p.value, v => setValue(p, v).then(ctx.reload)));
        if (!p.value) body.hidden = true;
      }
      head.append(h, body);
      c.append(head);
      renderInto(body, p.children || [], ctx);
      el.append(c);
      el.append(mk('div', 'gap'));
      continue;
    }
    const ctl = control(p, ctx);
    if (!ctl) continue;
    if (!card) { card = mk('div', 'card'); el.append(card); }
    card.append(ctl);
  }
}
function renderInto(body, props, ctx) {
  for (const p of props) {
    if (!p.visible) continue;
    if (p.kind === 'group') {
      const sub = mk('div', 'sub');
      const h = mk('div', 'head', p.label);
      const inner = mk('div', 'body');
      if (p.checkable) {
        h.append(switchCtl(p.value, v => setValue(p, v).then(ctx.reload)));
        if (!p.value) inner.hidden = true;
      }
      sub.append(h, inner);
      renderInto(inner, p.children || [], ctx);
      body.append(sub);
      continue;
    }
    const ctl = control(p, ctx);
    if (ctl) body.append(ctl);
  }
}

// A page of settings from the plugin, rendered into el; returns the reload function
function settingsBlock(el, pageId, onMissing) {
  const ctx = { page: pageId };
  ctx.reload = async () => {
    const data = await call('page', { page: pageId });
    const keep = el.scrollTop;
    el.textContent = '';
    if (data.missing) { if (onMissing) onMissing(el); return; }
    renderProps(el, data.props || [], ctx);
    el.scrollTop = keep;
  };
  ctx.reload();
  return ctx.reload;
}

// ---------- Overview ----------
let overview = null;
const pages = {};

function fmtMin(m) {
  if (m === undefined || m === null) return '';
  const h = Math.floor(m / 60), r = m % 60;
  return h ? `${h} h ${String(r).padStart(2, '0')} min` : `${r} min`;
}
function elementName(e) { return e.name.replace(/^FilMaNH\s+/, ''); }

let setupMsg = { text: '', at: 0 };
function drawSetupHero(el, ov) {
  const missing = (ov.elements || []).filter(e => !e.in_scene).length;
  const c = mk('div', 'card');
  const h = mk('div', 'hero');
  const txt = mk('div', 'txt');
  txt.append(mk('b', null, t('Window.Setup.Title')), mk('span', 'muted small', t('Window.Setup.Text')));
  const msg = mk('div', 'msg lok', setupMsg.text);
  msg.hidden = !setupMsg.text || Date.now() - setupMsg.at > 15000;
  h.append(txt, button(t('Window.Setup.Button'), async () => {
    const r = await call('setup_scenes');
    setupMsg = { text: r.text || '', at: Date.now() };
    refreshOverview();
  }, missing ? 'primary big' : 'big'));
  c.append(h, msg);
  el.append(c);
}

function drawConnection(el, ov) {
  const c = mk('div', 'card');
  const r = mk('div', 'row');
  r.append(statusLine(ov.link_text, ov.link_level, ov.link === 'online'));
  const ctl = mk('div', 'ctl');
  if (ov.pair_stage === 'idle') {
    if (ov.paired) ctl.append(button(t('Unpair.Button'), () => call('unpair').then(refreshOverview)));
    else ctl.append(button(t('Pair.Button'), () => call('pair').then(refreshOverview), 'primary'));
  }
  r.append(ctl);
  c.append(r);
  if (ov.pair_stage === 'running') c.append(mk('div', 'info', t('Pair.Running')));
  if (ov.pair_text) c.append(mk('div', 'info l' + (ov.pair_level || 0), ov.pair_text));
  if (ov.pair_stage === 'confirm') {
    const b = mk('div', 'row');
    b.append(mk('div', 'lbl'), (() => {
      const x = mk('div', 'ctl');
      x.append(button(t('Pair.CancelButton'), () => call('pair_cancel').then(refreshOverview)),
        button(t('Pair.ConfirmButton'), () => call('pair_confirm').then(refreshOverview), 'primary'));
      return x;
    })());
    c.append(b);
  }
  if (!ov.paired && ov.pair_stage === 'idle') c.append(mk('div', 'info', t('Pair.Help')));
  el.append(c);
}

function drawPrinters(el, ov) {
  const c = mk('div', 'card');
  if (!(ov.printers || []).length) c.append(mk('div', 'info', t('Window.NoPrinters')));
  for (const p of ov.printers || []) {
    let what;
    if (!p.connected) what = t('Window.Printer.Offline');
    else if (p.printing) {
      what = t('Window.Printer.Printing', { job: p.job || '', progress: p.progress ?? '–', time: fmtMin(p.remaining_min) || '–' });
    } else what = t('Window.Printer.Idle');
    const left = mk('div', 'printer');
    left.append(dot(p.printing ? 0 : p.connected ? -1 : 1));
    left.querySelector('.dot').className = 'dot ' + (p.printing ? 'ok' : p.connected ? '' : 'warn');
    left.append(mk('b', null, p.label), mk('span', 'what', what));
    const r = mk('div', 'row');
    r.append(left);
    if (p.printing && p.progress !== undefined) {
      const bar = mk('div', 'bar');
      const i = mk('i');
      i.style.width = Math.max(0, Math.min(100, p.progress)) + '%';
      bar.append(i);
      r.append(bar);
    }
    c.append(r);
  }
  if (ov.shown) c.append(mk('div', 'info', t('Window.Printer.Shown', { printer: ov.shown })));
  el.append(c);
}

function drawStream(el, ov) {
  const c = mk('div', 'card');
  c.append(row(statusLine(ov.streaming ? t('Window.Stream.On') : t('Window.Stream.Off'), 0, ov.streaming)));
  const auto = row(statusLine(ov.auto_live ? t('Window.AutoLive.On') : t('Window.AutoLive.Off'), 0, ov.auto_live),
    button(t('Window.Open'), () => app.show('stream')));
  c.append(auto);
  c.append(row(statusLine('YouTube: ' + ov.yt_text, ov.yt_level, ov.yt_signed_in),
    button(t('Window.Open'), () => app.show('youtube'))));
  if (ov.countdown_ms) {
    const s = Math.ceil(ov.countdown_ms / 1000);
    c.append(mk('div', 'info l1', t('Window.Countdown', { time: `${Math.floor(s / 60)}:${String(s % 60).padStart(2, '0')}` })));
  }
  el.append(c);
}

function drawElements(el, ov) {
  const c = mk('div', 'card');
  const els = (ov.elements || []).slice().sort((a, b) => ORDER.indexOf(a.section) - ORDER.indexOf(b.section));
  let own = 0;
  for (const e of els) {
    own += e.own_printer || 0;
    const name = mk('span', null, elementName(e));
    const badge = mk('span', 'badge' + (e.in_scene ? ' ok' : ''), e.in_scene ? t('Window.InScene') : t('Window.NotInScene'));
    const ctl = [badge];
    if (!e.in_scene) ctl.push(button(t('Window.AddToScene'), () => call('add', { section: e.section }).then(refreshOverview)));
    else ctl.push(button(t('Window.Open'), () => { app.show('elements'); openElement(e.section); }));
    c.append(row(name, ...ctl));
  }
  if (own) {
    c.append(row(mk('span', 'muted small', t('Window.OwnPrinter', { count: own })),
      button(t('Window.OwnPrinterReset'), () => call('own_printers_reset').then(refreshOverview))));
  }
  el.append(c);
}

// While the mouse button is down nothing is redrawn: the click would get lost with its button
let pressed = false;
addEventListener('pointerdown', () => { pressed = true; }, true);
for (const e of ['pointerup', 'pointercancel', 'blur']) addEventListener(e, () => setTimeout(() => { pressed = false; }, 0), true);

let commonReload = null;
async function refreshOverview() {
  const ov = await call('overview');
  overview = ov;
  if (pressed && pages.overview.dyn) return; // drawn with the next refresh
  const page = pages.overview;
  if (!page.dyn) {
    page.el.textContent = '';
    page.el.append(mk('h1', null, t('Window.Page.Overview')));
    page.dyn = {};
    for (const part of ['setup', 'conn', 'printers', 'common', 'stream', 'elements']) {
      if (part === 'conn') page.el.append(mk('h2', null, t('Window.Connection')));
      if (part === 'printers') page.el.append(mk('h2', null, t('Window.Printers')));
      if (part === 'common') page.el.append(mk('h2', null, t('Window.Look')));
      if (part === 'stream') page.el.append(mk('h2', null, t('Window.Stream')));
      if (part === 'elements') page.el.append(mk('h2', null, t('Window.Elements')));
      const d = mk('div');
      page.el.append(d);
      page.dyn[part] = d;
    }
  }
  // Only what changed is replaced (keeps the keyboard focus on a button)
  const draw = (part, fn) => {
    const d = page.dyn[part], fresh = mk('div');
    fn(fresh, ov);
    if (fresh.innerHTML === d.drawn) return;
    d.drawn = fresh.innerHTML;
    d.replaceChildren(...fresh.childNodes);
  };
  draw('setup', drawSetupHero);
  draw('conn', drawConnection);
  draw('printers', drawPrinters);
  draw('stream', drawStream);
  draw('elements', drawElements);
  if (!commonReload) commonReload = settingsBlock(page.dyn.common, 'common');
  if (pages.youtube.el && !pages.youtube.el.hidden) drawYouTubeStatus();
  document.getElementById('ver').textContent = ov.version ? 'Plugin ' + ov.version : '';
}

// ---------- Elements (one panel each) ----------
const elementPanels = {};
function drawElementsPage() {
  const el = pages.elements.el;
  const wasOpen = Object.entries(elementPanels).filter(([, p]) => p.box.classList.contains('open')).map(([k]) => k);
  for (const k of Object.keys(elementPanels)) delete elementPanels[k];
  el.textContent = '';
  el.append(mk('h1', null, t('Window.Page.Elements')));
  const els = ((overview && overview.elements) || []).slice().sort((a, b) => ORDER.indexOf(a.section) - ORDER.indexOf(b.section));
  for (const e of els) {
    const box = mk('div', 'card el');
    const head = mk('div', 'head');
    head.append(mk('span', 'chev', '›'), mk('span', 'name', elementName(e)),
      mk('span', 'badge' + (e.in_scene ? ' ok' : ''), e.in_scene ? t('Window.InScene') : t('Window.NotInScene')));
    const body = mk('div', 'body');
    head.addEventListener('click', () => toggleElement(e.section));
    box.append(head, body);
    el.append(box);
    elementPanels[e.section] = { box, body, loaded: false };
  }
  wasOpen.forEach(k => toggleElement(k, true));
}
function missingBlock(section) {
  return el => {
    const r = mk('div', 'row');
    r.append(mk('div', 'lbl muted', t('Window.Missing')),
      button(t('Window.AddToScene'), async () => {
        await call('add', { section });
        await refreshOverview();
        drawElementsPage();
        openElement(section);
      }, 'primary'));
    el.append(r);
  };
}
function toggleElement(section, open) {
  const p = elementPanels[section];
  if (!p) return;
  const on = open === undefined ? !p.box.classList.contains('open') : open;
  p.box.classList.toggle('open', on);
  if (on && !p.loaded) { p.loaded = true; settingsBlock(p.body, section, missingBlock(section)); }
}
function openElement(section) {
  toggleElement(section, true);
  const p = elementPanels[section];
  if (p) setTimeout(() => p.box.scrollIntoView({ block: 'start', behavior: 'smooth' }), 50);
}

// ---------- YouTube ----------
let ytSignedIn = null;
function drawYouTubeStatus() {
  const ov = overview;
  const y = pages.youtube;
  if (!ov || !y.login) return;
  y.status.textContent = '';
  y.status.append(statusLine(ov.yt_text, ov.yt_level, ov.yt_signed_in));
  if (ytSignedIn === ov.yt_signed_in) return;
  ytSignedIn = ov.yt_signed_in;
  const c = y.login;
  c.textContent = '';
  c.append(y.statusRow);
  if (ov.yt_signed_in) {
    if (ov.yt_expires_ms) {
      const d = new Date(ov.yt_expires_ms);
      c.append(mk('div', 'info', t('Window.YT.Expires', { date: d.toLocaleDateString() + ' ' + d.toLocaleTimeString([], { hour: '2-digit', minute: '2-digit' }) })));
    }
    if (ov.yt_write && !ov.yt_can_write) c.append(mk('div', 'info l1', t('Chat.WriteHelp')));
    const r = mk('div', 'row');
    r.append(mk('div', 'lbl'), button(t('Chat.Logout'), () => call('yt_logout').then(refreshOverview)));
    c.append(r);
    return;
  }
  const id = mk('input'); id.type = 'text'; id.value = ov.yt_client_id || ''; id.spellcheck = false;
  const secret = mk('input'); secret.type = 'password'; secret.autocomplete = 'off';
  const write = switchCtl(ov.yt_write, () => {});
  c.append(row(t('Chat.ClientId'), id), row(t('Chat.ClientSecret'), secret), row(t('Chat.Write'), write));
  c.append(mk('div', 'info', t('Chat.LoginHelp')));
  const r = mk('div', 'row');
  r.append(mk('div', 'lbl'), button(t('Chat.Login'), async () => {
    await call('yt_login', { client_id: id.value, secret: secret.value, write: write.querySelector('input').checked });
    secret.value = '';
    ytSignedIn = null;
    refreshOverview();
  }, 'primary'));
  c.append(r);
}
function drawYouTubePage() {
  const y = pages.youtube;
  y.el.textContent = '';
  y.el.append(mk('h1', null, t('Window.Page.YouTube')), mk('h2', null, t('Window.YT.Title')));
  y.login = mk('div', 'card');
  y.statusRow = mk('div', 'row');
  y.status = mk('div', 'lbl');
  y.statusRow.append(y.status);
  y.el.append(y.login, mk('h2', null, t('Window.YT.Settings')));
  const rest = mk('div');
  y.el.append(rest);
  ytSignedIn = null;
  drawYouTubeStatus();
  settingsBlock(rest, 'youtube');
}

// ---------- Stream ----------
function drawStreamPage() {
  const el = pages.stream.el;
  el.textContent = '';
  el.append(mk('h1', null, t('Window.Page.Stream')), mk('div', 'muted small', t('Window.Stream.Help')), mk('div', 'gap'));
  const body = mk('div');
  el.append(body);
  settingsBlock(body, 'stream');
}

// ---------- Navigation ----------
const app = {
  current: 'overview',
  show(id) {
    if (['status', 'laufband', 'ereignisse', 'werbung', 'modell', 'chat', 'musik', 'kamera'].includes(id)) {
      app.show('elements');
      openElement(id);
      return;
    }
    if (!pages[id]) id = 'overview';
    app.current = id;
    for (const [k, p] of Object.entries(pages)) p.el.hidden = k !== id;
    document.querySelectorAll('#nav a').forEach(a => a.classList.toggle('on', a.dataset.page === id));
    if (id === 'stream') drawStreamPage();
    if (id === 'elements') drawElementsPage();
    if (id === 'youtube') drawYouTubePage();
    if (id === 'overview') { if (commonReload) commonReload(); refreshOverview(); }
    document.getElementById('main').scrollTop = 0;
  },
  reply(id, data) {
    const r = waiting.get(id);
    if (r) { waiting.delete(id); r(data); }
  },
};
window.app = app;

async function start() {
  const strings = await call('strings', { keys: KEYS.map(k => ({ k })) });
  S = strings || {};
  document.querySelectorAll('[data-t]').forEach(e => { e.textContent = t(e.dataset.t); });
  for (const id of ['overview', 'stream', 'elements', 'youtube']) pages[id] = { el: document.getElementById('page-' + id) };
  document.querySelectorAll('#nav a').forEach(a => a.addEventListener('click', () => app.show(a.dataset.page)));
  await refreshOverview();
  window.webkit.messageHandlers.filmanh.postMessage({ t: 'ready' });
  // Live parts of the overview; settings pages are not redrawn while you edit them
  setInterval(() => {
    if (document.hidden) return;
    if (app.current === 'overview' || app.current === 'youtube') refreshOverview();
  }, 2000);
}
start();
