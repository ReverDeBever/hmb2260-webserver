// Dashboard for the HMB2260. Reads /api/status every two seconds and draws the graphs itself.
'use strict';

const KEEP = 900;                       // samples, like the server
const $ = id => document.getElementById(id);
const root = document.documentElement;

let interval = 2000, minutes = 5, table = false, failures = 0, timer = 0, busy = false;
let last = 0;                           // number of the newest sample we have
let lastAt = 0;                         // when it arrived, 0 = nothing yet
let totalKb = 0;
const data = { cpu: [], mem: [], rx: [], tx: [] };

/* ---- Text ---------------------------------------------------------------- */

const none = 'Not available';
function size(bytes) {
  if (bytes == null) return none;
  const units = ['B', 'KB', 'MB', 'GB', 'TB'];
  let i = 0;
  while (bytes >= 1024 && i < 4) { bytes /= 1024; i++; }
  return `${i && bytes < 100 ? bytes.toFixed(1) : Math.round(bytes)} ${units[i]}`;
}
const speed = bytes => `${size(bytes)}/s`;
const percent = v => v == null ? none : `${v.toFixed(1)}%`;
const clock = t => new Date(t).toLocaleTimeString([], { hour: '2-digit', minute: '2-digit', second: '2-digit' });
function duration(s) {
  const d = Math.floor(s / 86400), h = Math.floor(s / 3600) % 24, m = Math.floor(s / 60) % 60;
  return d ? `${d} d ${h} h` : h ? `${h} h ${m} min` : m ? `${m} min ${s % 60} s` : `${s} s`;
}
const pick = (o, path) => path.split('.').reduce((v, k) => v?.[k], o);
const set = (el, text) => { if (el.textContent !== text) el.textContent = text; };
function row(cells, numbersFrom) {
  const tr = document.createElement('tr');
  cells.forEach((text, i) => {
    const td = tr.insertCell();
    td.textContent = text;
    if (i >= numbersFrom) td.className = 'n';
  });
  return tr;
}
function meter(el, value) {
  el.dataset.level = value >= 95 ? 'critical' : value >= 85 ? 'warning' : '';
  el.firstElementChild.style.width = `${Math.min(100, value || 0)}%`;
}

/* ---- Graphs -------------------------------------------------------------- */

const NS = 'http://www.w3.org/2000/svg';
function svg(parent, tag, attrs, text) {
  const el = document.createElementNS(NS, tag);
  for (const k in attrs) el.setAttribute(k, attrs[k]);
  if (text) el.textContent = text;
  parent.append(el);
  return el;
}

// The next round number, so that the axis has clean labels
function ceiling(v, binary) {
  let unit = 1;
  if (binary) while (v / unit >= 1000) unit *= 1024;
  else while (v / unit > 10) unit *= 10;
  let step = 1;
  while (v / unit > step * 10) step *= 10;
  return unit * step * [1, 2, 4, 5, 8, 10].find(n => v / unit <= n * step);
}

class Chart {
  constructor(id, { label, series, format, floor, cap, binary }) {
    Object.assign(this, { box: $(id), label, series, format, floor, cap, binary, at: null });
    this.svg = svg(this.box, 'svg', { tabindex: 0, role: 'img' });
    this.tip = document.createElement('div');
    this.tip.className = 'tip';
    this.tip.hidden = true;
    this.empty = document.createElement('div');
    this.empty.className = 'empty';
    this.empty.textContent = 'Collecting data';
    this.box.append(this.tip, this.empty);
    this.svg.addEventListener('pointermove', e => {
      const x = e.clientX - this.svg.getBoundingClientRect().left;
      this.show(Math.round((x - this.left) / this.step));
    });
    for (const type of ['pointerleave', 'blur']) this.svg.addEventListener(type, () => this.show(null));
    this.svg.addEventListener('keydown', e => {
      const move = { ArrowLeft: -1, ArrowRight: 1 }[e.key];
      if (move) { e.preventDefault(); this.show((this.at ?? this.points) + move * (e.shiftKey ? 10 : 1)); }
    });
    new ResizeObserver(() => this.draw()).observe(this.box);
  }

  draw() {
    const w = this.box.clientWidth, h = this.box.clientHeight;
    if (!w) return;
    this.points = minutes * 60000 / interval;           // places on the time line, 0 = oldest
    const values = this.series.map(s => data[s.key].slice(-this.points - 1));
    const count = values[0].length;
    this.values = values;
    this.offset = this.points + 1 - count;
    this.empty.hidden = count > 1;
    this.svg.replaceChildren();
    if (count < 2) return;

    let top = this.floor;
    for (const list of values) for (const v of list) if (v > top) top = v;
    top = ceiling(top, this.binary);
    if (this.cap) top = Math.min(top, this.cap());
    const ticks = [0, .5, 1].map(f => top * f);
    this.left = 8 + Math.max(...ticks.map(t => this.format(t).length)) * 7;
    const right = w - 6, bottom = h - 22, upper = 8;
    this.step = (right - this.left) / this.points;
    this.x = i => this.left + i * this.step;
    this.y = v => bottom - Math.min(v, top) / top * (bottom - upper);
    this.upper = upper; this.bottom = bottom; this.width = w;

    for (const t of ticks) {
      const y = Math.round(this.y(t)) + .5;
      svg(this.svg, 'line', { x1: this.left, x2: right, y1: y, y2: y, class: t ? 'grid' : 'base' });
      svg(this.svg, 'text', { x: this.left - 8, y: y + 4, 'text-anchor': 'end' }, this.format(t));
    }
    const parts = w >= 420 && minutes < 30 ? 5 : minutes === 5 ? 2 : 3;
    for (let i = 0; i <= parts; i++) {
      const ago = minutes * (parts - i) / parts;
      svg(this.svg, 'text', { x: this.x(this.points * i / parts), y: h - 4,
        'text-anchor': i === parts ? 'end' : i ? 'middle' : 'start' }, ago ? `−${+ago.toFixed(1)} min` : 'now');
    }

    this.series.forEach((s, n) => {
      const line = values[n].map((v, i) => `${this.x(i + this.offset).toFixed(1)},${this.y(v).toFixed(1)}`).join('L');
      if (this.series.length === 1)
        svg(this.svg, 'path', { d: `M${this.x(this.offset).toFixed(1)},${bottom}L${line}L${right},${bottom}Z`, style: `fill:var(${s.color});opacity:.1` });
      svg(this.svg, 'path', { d: `M${line}`, style: `fill:none;stroke:var(${s.color});stroke-width:2;stroke-linejoin:round;stroke-linecap:round` });
    });
    const now = this.series.map((s, n) => `${s.name} ${this.format(values[n].at(-1), true)}`).join(', ');
    this.svg.setAttribute('aria-label', `${this.label}, last ${minutes} minutes. Now: ${now}. Use the arrow keys to read values.`);
    this.cursor = svg(this.svg, 'g', {});
    this.show(this.at);
  }

  show(at) {
    if (at !== null && this.values?.[0].length > 1)
      at = Math.max(this.offset, Math.min(this.points, at));
    else at = null;
    this.at = at;
    this.cursor?.replaceChildren();
    this.tip.hidden = at === null;
    if (at === null) return;
    const x = this.x(at);
    svg(this.cursor, 'line', { x1: x, x2: x, y1: this.upper, y2: this.bottom, class: 'hair' });
    const time = document.createElement('div');
    time.textContent = clock(lastAt - (this.points - at) * interval);
    this.tip.replaceChildren(time);
    this.series.forEach((s, n) => {
      const v = this.values[n][at - this.offset];
      svg(this.cursor, 'circle', { cx: x, cy: this.y(v), r: 4, style: `fill:var(${s.color});stroke:var(--card);stroke-width:2` });
      const line = document.createElement('div'), key = document.createElement('i'), b = document.createElement('b');
      key.style.setProperty('--c', `var(${s.color})`);
      b.textContent = this.format(v, true);
      line.append(key, b, s.name);
      this.tip.append(line);
    });
    const space = this.tip.offsetWidth + 12;
    this.tip.style.transform = `translate(${x + space < this.width ? x + 12 : Math.max(0, x - space)}px, 4px)`;
  }
}

const charts = [
  new Chart('c-cpu', { label: 'CPU usage', floor: 10, cap: () => 100,
    series: [{ key: 'cpu', name: 'CPU', color: '--cpu' }],
    format: (v, exact) => exact ? percent(v) : `${+v.toFixed(1)}%` }),
  new Chart('c-mem', { label: 'Memory in use', floor: 8 << 20, binary: true, cap: () => totalKb * 1024 || Infinity,
    series: [{ key: 'mem', name: 'In use', color: '--mem' }],
    format: (v, exact) => exact ? size(v) : axis(v) }),
  new Chart('c-net', { label: 'Network speed', floor: 4096, binary: true,
    series: [{ key: 'rx', name: 'Download', color: '--rx' }, { key: 'tx', name: 'Upload', color: '--tx' }],
    format: (v, exact) => exact ? speed(v) : `${axis(v)}/s` }),
];
function axis(bytes) { return size(bytes).replace('.0 ', ' '); }

function drawTable() {
  const points = Math.min(minutes * 60000 / interval, data.cpu.length), per = minutes * 60000 / interval / 30;
  const rows = [];
  for (let end = data.cpu.length; end > data.cpu.length - points; end -= per) {
    const mean = key => { const part = data[key].slice(Math.max(0, end - per), end); return part.reduce((a, b) => a + b, 0) / part.length; };
    rows.push(row([clock(lastAt - (data.cpu.length - end) * interval), percent(mean('cpu')), size(mean('mem')), speed(mean('rx')), speed(mean('tx'))], 1));
  }
  $('table').querySelector('tbody').replaceChildren(...rows);
}
function drawHistory() { if (table) drawTable(); else for (const c of charts) c.draw(); }

/* ---- Values -------------------------------------------------------------- */

function show(s) {
  for (const el of document.querySelectorAll('[data-v]')) set(el, String(pick(s, el.dataset.v) ?? none));
  for (const el of document.querySelectorAll('[data-kb]')) {
    const v = pick(s, el.dataset.kb);
    set(el, size(v == null ? null : v * 1024));
  }
  const { cpu, memory, network, filesystems } = s;
  totalKb = memory.totalKb;
  set($('cpu-now'), cpu.usagePercent == null ? 'Measuring' : percent(cpu.usagePercent));
  meter($('cpu-meter'), cpu.usagePercent);
  for (const el of document.querySelectorAll('.load')) set(el, cpu.load.map(v => v == null ? '–' : v.toFixed(2)).join(' · '));
  set($('mem-now'), percent(memory.usedPercent));
  meter($('mem-meter'), memory.usedPercent);
  set($('mem-sub'), `${size(memory.usedKb * 1024)} of ${size(memory.totalKb * 1024)}`);
  set($('uptime'), duration(s.uptime));
  set($('temp'), `CPU temperature: ${cpu.temperatureC == null ? 'no sensor available' : `${cpu.temperatureC} °C`}`);

  const cards = network.interfaces.filter(i => i.name !== 'lo');
  const sum = key => cards.reduce((n, i) => n + i[key], 0);
  set($('rx-now'), speed(sum('rxRate')));
  set($('tx-now'), speed(sum('txRate')));
  const main = cards.find(i => i.ip) || cards[0];
  set($('net-sub'), main ? `${main.name}: ${main.ip || 'no address'}` : 'No network card');
  $('interfaces').replaceChildren(...[...cards, ...network.interfaces.filter(i => i.name === 'lo')].map(i => row([
    i.name === 'lo' ? 'lo (internal)' : i.name,
    i.name === 'lo' && !i.ip ? 'Not used' : { up: 'Connected', down: 'Disconnected', unknown: 'Unknown' }[i.state] || i.state || 'Unknown',
    i.ip || '–', i.speedMbps ? `${i.speedMbps} Mbit/s${i.duplex ? `, ${i.duplex} duplex` : ''}` : '–',
    i.name === 'lo' ? '–' : i.mac || '–', size(i.rxBytes), size(i.txBytes), String(i.rxErrors + i.txErrors), String(i.rxDropped + i.txDropped)], 5)));

  $('disks').replaceChildren(...filesystems.map(f => {
    const box = document.createElement('div'), name = document.createElement('b'), bar = document.createElement('div'), note = document.createElement('p');
    const ram = f.type === 'rootfs' || f.type === 'tmpfs';
    box.className = 'disk'; bar.className = 'meter'; note.className = 'sub';
    name.textContent = f.mount === '/' && ram ? 'Files in memory (/)' : f.mount;
    bar.append(document.createElement('i'));
    meter(bar, 100 * f.usedKb / f.totalKb);
    note.textContent = `${size(f.usedKb * 1024)} of ${size(f.totalKb * 1024)} used, type ${f.type}.${ram ? ' Emptied when the box restarts.' : ''}`;
    box.append(name, bar, note);
    return box;
  }));
  if (!filesystems.length) $('disks').textContent = none;
}

/* ---- Connection ---------------------------------------------------------- */

function state(name, text) {
  $('link').dataset.state = name;
  set($('link').lastElementChild, text);
  root.classList.toggle('stale', name === 'lost');
}

async function get(url) {
  const r = await fetch(url, { cache: 'no-store', signal: AbortSignal.timeout(4000) });
  if (!r.ok) throw new Error(`HTTP ${r.status}`);
  return r.json();
}

async function load() {
  const h = await get(`/api/history?since=${last}`);
  if (h.from !== last) for (const k in data) data[k] = [];
  interval = h.intervalMs;
  data.cpu.push(...h.cpuPercent);
  data.mem.push(...h.memUsedKb.map(v => v * 1024));
  data.rx.push(...h.rxRate);
  data.tx.push(...h.txRate);
  for (const k in data) data[k] = data[k].slice(-KEEP);
  last = h.to;
}

async function update() {
  clearTimeout(timer);
  if (busy) return;
  busy = true;
  try {
    const s = await get('/api/status');
    if (s.sample < last) last = -1;                     // the box has restarted: get everything
    if (s.sample !== last || !data.cpu.length) {
      await load();                                     // only what is new
      lastAt = Date.now();
    }
    show(s);
    drawHistory();
    failures = 0;
    state('ok', 'Connected');
  } catch (e) {
    failures++;
    if (failures > 1 || Date.now() - lastAt > 5000) state('lost', lastAt ? `No connection since ${clock(lastAt)}, retrying` : 'No connection, retrying');
    if (!(e instanceof TypeError || e.name === 'TimeoutError' || /^HTTP/.test(e.message))) console.error(e);
  }
  busy = false;
  if (!document.hidden) timer = setTimeout(update, failures > 1 ? 4000 : interval);
}

/* ---- Controls ------------------------------------------------------------ */

function themeLabel() { $('theme').textContent = root.dataset.theme === 'dark' ? 'Light theme' : 'Dark theme'; }
$('theme').onclick = () => {
  root.dataset.theme = root.dataset.theme === 'dark' ? 'light' : 'dark';
  try { localStorage.theme = root.dataset.theme; } catch { /* private window */ }
  themeLabel();
};
themeLabel();

for (const b of document.querySelectorAll('[data-minutes]')) b.onclick = () => {
  minutes = +b.dataset.minutes;
  for (const o of document.querySelectorAll('[data-minutes]')) o.setAttribute('aria-pressed', o === b);
  for (const c of charts) c.at = null;
  drawHistory();
};
$('as-table').onclick = () => {
  table = !table;
  $('as-table').setAttribute('aria-pressed', table);
  $('charts').hidden = table;
  $('table').hidden = !table;
  drawHistory();
};

// Mark the section being read in the menu. A clicked one stays marked until the reader scrolls.
const links = [...document.querySelectorAll('nav a')];
let chosen = null;
function mark() {
  const places = links.map(a => ({ a, top: document.querySelector(a.hash).getBoundingClientRect().top }));
  const passed = scrollY < 10 ? [places[0]] : places.filter(p => p.top <= 160);
  const lowest = Math.max(...passed.map(p => p.top));
  const current = chosen || (passed.find(p => p.top === lowest) || places[0]).a;
  for (const a of links) a === current ? a.setAttribute('aria-current', 'true') : a.removeAttribute('aria-current');
}
for (const a of links) a.addEventListener('click', () => { chosen = a; mark(); });
for (const type of ['wheel', 'touchmove', 'keydown']) addEventListener(type, () => { chosen = null; }, { passive: true });
addEventListener('scroll', mark, { passive: true });
document.addEventListener('visibilitychange', () => { if (!document.hidden) update(); });
update();
