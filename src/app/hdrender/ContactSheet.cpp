#include "HdRender.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>

namespace bld::hdrender {

namespace {

// The page: data comes in at the two marks. Everything is in the one file, so
// it can be opened from disk or sent to somebody.
constexpr const char* kPage = R"html(<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>HD part pictures: review</title>
<style>
:root { color-scheme: light dark; --bg: #f4f5f7; --card: #fff; --line: #d0d4da; --text: #1d2127; --soft: #5b6470; --bad: #b3261e; --good: #1c7a3d; --accent: #1f5fbf; }
@media (prefers-color-scheme: dark) { :root { --bg: #16181c; --card: #21242a; --line: #3a3f48; --text: #e8eaee; --soft: #a3abb7; --bad: #ff8a80; --good: #7bd397; --accent: #8ab4f8; } }
* { box-sizing: border-box; }
body { margin: 0; font: 15px/1.45 system-ui, sans-serif; background: var(--bg); color: var(--text); }
header { position: sticky; top: 0; z-index: 2; background: var(--card); border-bottom: 1px solid var(--line); padding: 10px 16px; }
h1 { font-size: 18px; margin: 0 0 6px; }
.bar { display: flex; flex-wrap: wrap; gap: 8px 16px; align-items: center; }
.bar label { display: inline-flex; gap: 6px; align-items: center; }
select, button, input[type=text] { font: inherit; color: inherit; background: var(--bg); border: 1px solid var(--line); border-radius: 6px; padding: 5px 10px; }
button { cursor: pointer; }
button:focus-visible, select:focus-visible, input:focus-visible { outline: 2px solid var(--accent); outline-offset: 1px; }
button[aria-pressed=true].accept { background: var(--good); color: var(--card); }
button[aria-pressed=true].redo { background: var(--bad); color: var(--card); }
main { padding: 16px; display: grid; gap: 16px; grid-template-columns: repeat(auto-fill, minmax(min(100%, 560px), 1fr)); }
article { background: var(--card); border: 1px solid var(--line); border-radius: 10px; padding: 12px; content-visibility: auto; contain-intrinsic-size: 560px 460px; }
h2 { font-size: 15px; margin: 0; overflow-wrap: anywhere; }
.soft { color: var(--soft); font-size: 13px; overflow-wrap: anywhere; }
.pair { display: grid; grid-template-columns: 1fr 1fr; gap: 10px; margin: 10px 0; }
figure { margin: 0; min-width: 0; }
figcaption { font-size: 12px; color: var(--soft); }
.pic { position: relative; width: 100%; background: repeating-conic-gradient(#e3e3e3 0 25%, #f8f8f8 0 50%) 0 0 / 16px 16px; }
.pic img { display: block; width: 100%; height: auto; }
.old img { image-rendering: pixelated; }
.pic svg { position: absolute; inset: 0; width: 100%; height: 100%; overflow: visible; display: none; }
body.cross .pic svg { display: block; }
.tag { display: inline-block; border: 1px solid currentColor; border-radius: 99px; padding: 0 9px; margin-bottom: 6px; font-size: 13px; font-weight: 600; }
article.first { border: 2px solid var(--bad); }
.big .pair { grid-template-columns: 1fr; }
.big { grid-column: 1 / -1; }
.bad { color: var(--bad); }
.good { color: var(--good); }
.numbers { font-variant-numeric: tabular-nums; font-size: 13px; }
.choose { display: flex; gap: 8px; margin-top: 8px; }
.choose input { flex: 1; min-width: 0; }
@media (max-width: 600px) { header { position: static; } main { padding: 10px; } .choose { flex-wrap: wrap; } .choose input { flex-basis: 100%; } .choose button { flex: 1; min-height: 44px; } }
</style>
</head>
<body>
<header>
<h1>HD part pictures: review</h1>
<div class="bar">
<label>Folder <select id="folder"><option value="">All</option></select></label>
<label>Show <select id="show">
<option value="">Everything</option><option value="look">Look at these first</option><option value="drawn">Drawn</option><option value="passed">Passed</option><option value="failing">Failed a check</option>
<option value="skipped">Skipped</option><option value="open">Not chosen yet</option><option value="redo">To redo</option></select></label>
<label><input type="checkbox" id="cross"> Connections</label>
<button id="export">Export choices (JSON)</button>
<span id="count" class="soft" role="status"></span>
</div>
</header>
<main id="list"></main>
<script id="data" type="application/json">@DATA@</script>
<script>
'use strict';
const report = JSON.parse(document.getElementById('data').textContent);
const store = 'bld-hd-review ' + location.pathname;
let choices = {};
try { choices = JSON.parse(localStorage.getItem(store)) || {}; } catch { /* private window: kept until the page closes */ }
const save = () => { try { localStorage.setItem(store, JSON.stringify(choices)); } catch { /* as above */ } };
const el = (tag, props = {}, ...kids) => { const e = Object.assign(document.createElement(tag), props); e.append(...kids); return e; };
const id = p => p.folder + '/' + p.part;
const colorOnly = p => p.reasons.length > 0 && p.reasons.every(r => r.startsWith('color:'));
// What to show first: wrong or odd-looking, then only the color off, then fine, then not drawn.
const rank = p => p.status === 'skipped' ? 3 : p.look || (p.reasons.length && !colorOnly(p)) ? 0 : p.reasons.length ? 1 : 2;
const tags = ['Look at this first', 'Only the color differs', 'Passed', 'Not drawn'];
const state = p => p.status === 'skipped' ? 'skipped' : p.reasons.length ? 'failing' : 'passed';

function crosses(p) {
  const ns = 'http://www.w3.org/2000/svg';
  const [w, h] = p.gif.map(v => v / 8);
  const svg = document.createElementNS(ns, 'svg');
  svg.setAttribute('viewBox', `${-w / 2} ${-h / 2} ${w} ${h}`);
  svg.setAttribute('aria-hidden', 'true');
  for (const c of (p.check ? p.check.connections : [])) {
    const g = document.createElementNS(ns, 'g');
    g.setAttribute('transform', `translate(${c.x} ${c.y}) rotate(${c.angle})`);
    g.setAttribute('stroke', c.ok ? '#e000e0' : '#ff2000');
    g.setAttribute('stroke-width', '2');
    const path = document.createElementNS(ns, 'path');
    path.setAttribute('d', 'M-.5-.5 .5 .5M-.5 .5 .5-.5M0 0H1.5M1-.35 1.5 0 1 .35');
    path.setAttribute('fill', 'none');
    path.setAttribute('vector-effect', 'non-scaling-stroke');
    g.append(path);
    svg.append(g);
  }
  return svg;
}

function picture(p, src, kind, caption) {
  const img = el('img', { src, alt: `${caption} of ${p.part}`, loading: 'lazy', width: p.gif[0] * 4, height: p.gif[1] * 4 });
  const box = el('div', { className: 'pic ' + kind }, img, crosses(p));
  return el('figure', {}, box, el('figcaption', { textContent: caption }));
}

function card(p) {
  const s = state(p);
  const c = el('article', {});
  c.classList.toggle('first', rank(p) === 0);
  c.append(el('div', { className: 'tag ' + ['bad', 'soft', 'good', 'soft'][rank(p)], textContent: tags[rank(p)] }));
  c.append(el('h2', { textContent: `${p.folder} / ${p.part}` }), el('div', { textContent: p.name }));
  if (p.ldraw) c.append(el('div', { className: 'soft', textContent: `LDraw ${p.ldraw}: ${p.ldrawTitle}` }));
  if (p.why) c.append(el('div', { className: 'soft', textContent: `Why this one: ${p.why}` }));
  if (p.old) {
    const pair = el('div', { className: 'pair' }, picture(p, p.old, 'old', 'Old (x4)'));
    if (p.hd) pair.append(picture(p, p.hd, 'new', 'HD'));
    const bigger = el('button', { type: 'button', textContent: 'Bigger' });
    bigger.onclick = () => { bigger.textContent = c.classList.toggle('big') ? 'Smaller' : 'Bigger'; };
    c.append(pair, bigger);
  }
  if (p.check) {
    const k = p.check;
    c.append(el('div', { className: 'numbers', textContent:
      `Shape overlap ${k.iou.toFixed(3)} · box off ${k.boxOffPx} px · center off ${k.centroidOffPx.toFixed(2)} px · color ΔE ${k.deltaE.toFixed(1)} · match ${k.match.toFixed(2)} (best other way round ${k.matchTurned.toFixed(2)})` }));
  }
  if (p.look) c.append(el('div', { className: 'bad', textContent: 'Seen by eye: ' + p.look }));
  if (p.reasons.length) for (const r of p.reasons) c.append(el('div', { className: s === 'skipped' ? 'soft' : 'bad', textContent: (s === 'skipped' ? 'Skipped: ' : 'Failed: ') + r }));
  else if (p.check) c.append(el('div', { className: 'good', textContent: 'All checks passed' }));
  if (p.hd) {
    const note = el('input', { type: 'text', placeholder: 'What should change?', ariaLabel: `Note for ${p.part}`, value: choices[id(p)]?.note || '' });
    const buttons = ['accept', 'redo'].map(v => el('button', { type: 'button', className: v, textContent: v === 'accept' ? 'Accept' : 'Redo' }));
    const show = () => buttons.forEach(b => b.setAttribute('aria-pressed', String(choices[id(p)]?.choice === b.className)));
    const set = change => {
      const now = { ...choices[id(p)], ...change };
      if (now.choice || now.note) choices[id(p)] = now; else delete choices[id(p)];
      save(); show(); count();
    };
    for (const b of buttons) b.onclick = () => set({ choice: choices[id(p)]?.choice === b.className ? undefined : b.className });
    note.onchange = () => set({ note: note.value.trim() || undefined });
    show();
    c.append(el('div', { className: 'choose' }, ...buttons, note));
  }
  return c;
}

const folder = document.getElementById('folder'), show = document.getElementById('show'), list = document.getElementById('list');
const cards = [...report.parts].sort((a, b) => rank(a) - rank(b)).map(p => [p, card(p)]);
for (const f of Object.keys(report.folders)) folder.append(el('option', { value: f, textContent: f || 'Main folder' }));
list.append(...cards.map(c => c[1]));
let shown = 0;
function count() {
  const all = Object.values(choices);
  document.getElementById('count').textContent =
    `${shown} of ${cards.length} shown · ${all.filter(c => c.choice === 'accept').length} accepted, ${all.filter(c => c.choice === 'redo').length} to redo · ${report.ldraw}`;
}
function filter() {
  const want = show.value;
  shown = 0;
  for (const [p, c] of cards) {
    const s = state(p), choice = choices[id(p)]?.choice;
    const ok = (!folder.value || p.folder === folder.value) && (!want || want === s || (want === 'look' && rank(p) === 0) || (want === 'drawn' && p.hd) || (want === 'open' && p.hd && !choice) || (want === 'redo' && choice === 'redo'));
    c.hidden = !ok;
    if (ok) ++shown;
  }
  count();
}
folder.onchange = show.onchange = filter;
document.getElementById('cross').onchange = e => document.body.classList.toggle('cross', e.target.checked);
document.getElementById('export').onclick = () => {
  const parts = {};
  for (const [p] of cards) if (choices[id(p)]) parts[id(p)] = choices[id(p)];
  const url = URL.createObjectURL(new Blob([JSON.stringify({ ldraw: report.ldraw, parts }, null, 2)], { type: 'application/json' }));
  el('a', { href: url, download: 'hd-review.json' }).click();
  setTimeout(() => URL.revokeObjectURL(url), 1000);
};
filter();
</script>
</body>
</html>
)html";

QString dataUrl(const QString& path, const char* type) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    return QStringLiteral("data:%1;base64,").arg(QLatin1String(type)) + QString::fromLatin1(f.readAll().toBase64());
}

}  // namespace

QByteArray contactSheet(const Report& report, const QString& library, const QString& out) {
    QJsonObject data = report.toJson();
    QJsonArray parts = data.value(QStringLiteral("parts")).toArray();
    for (qsizetype i = 0; i < parts.size(); ++i) {
        const PartResult& p = report.parts[i];
        const QString stem = QLatin1Char('/') + p.folder + QLatin1Char('/') + p.key;
        QJsonObject o = parts[i].toObject();
        if (p.gifSize.isValid() && !p.gifSize.isEmpty()) o[QStringLiteral("old")] = dataUrl(library + stem + QStringLiteral(".gif"), "image/gif");
        if (p.status == Status::Rendered) o[QStringLiteral("hd")] = dataUrl(out + stem + QStringLiteral(".png"), "image/png");
        parts[i] = o;
    }
    data[QStringLiteral("parts")] = parts;
    QByteArray json = QJsonDocument(data).toJson(QJsonDocument::Compact);
    json.replace("<", "\\u003c");  // no part name can end the script element
    QByteArray page(kPage);
    page.replace("@DATA@", json);
    return page;
}

}  // namespace bld::hdrender
