const MERMAID = 'https://cdn.jsdelivr.net/npm/mermaid@13.0.0/dist/mermaid.min.js';
const MERMAID_SRI = 'sha384-TxQHtmX41zT7+Usuq2Lc2q3Scx8O5jnvSSzQp9Gc4i6ikEsihcZ8gi3eLehP3b5F';
const $ = s => document.querySelector(s);

// Diagrams: mermaid needs resolved colours, so it draws again when the theme changes.
const diagrams = [...document.querySelectorAll('.mermaid')].map(el => [el, el.textContent]);
const titles = [...document.querySelectorAll('article :is(h1, h2, h3, h4)')];
function colour(name) {
  const probe = document.body.appendChild(document.createElement('i'));
  probe.style.color = `var(--${name})`;
  const [r, g, b] = getComputedStyle(probe).color.match(/[\d.]+/g);
  probe.remove();
  return '#' + [r, g, b].map(v => (+v).toString(16).padStart(2, '0')).join('');
}
let drawing = Promise.resolve();
async function draw() {
  const [paper, card, ink, dim, line, node, co] = ['paper', 'card', 'ink', 'dim', 'line', 'node', 'co'].map(colour);
  mermaid.initialize({
    startOnLoad: false, theme: 'base', securityLevel: 'strict',
    fontFamily: getComputedStyle(document.body).fontFamily,
    flowchart: { useMaxWidth: false }, sequence: { useMaxWidth: false }, state: { useMaxWidth: false }, class: { useMaxWidth: false },
    themeVariables: {
      background: card, mainBkg: paper, primaryColor: paper, primaryTextColor: ink, primaryBorderColor: co,
      secondaryColor: card, tertiaryColor: card, tertiaryBorderColor: line, tertiaryTextColor: ink, lineColor: dim, textColor: ink,
      clusterBkg: card, clusterBorder: node, edgeLabelBackground: card, noteBkgColor: card, noteTextColor: ink, noteBorderColor: node,
      actorBkg: paper, actorBorder: co, actorTextColor: ink, actorLineColor: node, signalColor: dim, signalTextColor: ink,
      labelBoxBkgColor: card, labelBoxBorderColor: node, labelTextColor: ink, loopTextColor: ink, activationBkgColor: line, activationBorderColor: node,
    },
  });
  for (const [i, [el, source]] of diagrams.entries()) {
    try {
      el.innerHTML = (await mermaid.render(`dia-${i}`, source)).svg;
      const heading = titles.findLast(h => h.compareDocumentPosition(el) & Node.DOCUMENT_POSITION_FOLLOWING);
      el.firstElementChild.setAttribute('aria-label', `${heading.textContent}：架構圖`);
      el.previousElementSibling.hidden = false;
    } catch (error) { console.error(error); el.textContent = source; }
  }
}
if (diagrams.length) {
  const script = Object.assign(document.createElement('script'), { src: MERMAID, integrity: MERMAID_SRI, crossOrigin: 'anonymous' });
  script.onload = async () => {
    await document.fonts.ready;
    const redraw = () => { drawing = drawing.then(draw); };
    redraw();
    addEventListener('themechange', redraw);
  };
  document.head.append(script);
}

// Enlarged diagram: at least its natural size, up to twice that when the window has room.
const view = $('.view'), stage = $('.view div');
document.querySelectorAll('.dia').forEach(dia => dia.addEventListener('click', () => {
  const svg = dia.querySelector('svg')?.cloneNode(true);
  if (!svg) return;
  stage.replaceChildren(svg);
  view.showModal();
  const { width, height } = svg.viewBox.baseVal;
  const scale = Math.max(1, Math.min(2, (stage.clientWidth - 32) / width, (stage.clientHeight - 32) / height));
  Object.assign(svg.style, { maxWidth: 'none', width: `${width * scale}px`, height: `${height * scale}px` });
  svg.querySelector('.node, .actor')?.scrollIntoView({ block: 'center', inline: 'center', behavior: 'instant' });
}));

// Page tree on narrow screens
$('.menu').addEventListener('click', e => e.currentTarget.setAttribute('aria-expanded', $('.tree').classList.toggle('open')));
$('.tree [aria-current]')?.scrollIntoView({ block: 'nearest' });

// "On this page" marks the last heading above the top fifth of the window.
const heads = [...document.querySelectorAll('.toc a')].map(a => [a, document.getElementById(decodeURIComponent(a.hash.slice(1)))]);
function spot() {
  const now = heads.findLast(([, h]) => h.getBoundingClientRect().top < innerHeight / 5);
  heads.forEach(h => (h === now ? h[0].setAttribute('aria-current', 'true') : h[0].removeAttribute('aria-current')));
}
addEventListener('scroll', () => requestAnimationFrame(spot), { passive: true });
spot();

// Search: every word must appear in the section; page titles rank first, then headings, then text.
const dialog = $('.search'), input = $('.search input'), list = $('.search ol'), status = $('.search p');
let index;
async function openSearch() {
  if (dialog.open) return;
  dialog.showModal();
  input.select();
  try {
    index ??= await fetch('search.json').then(r => (r.ok ? r.json() : Promise.reject(new Error(r.status))));
    search();
  } catch (error) {
    console.error(error);
    status.textContent = '無法載入搜尋索引，請重新開啟搜尋。';
  }
}
function marked(text, words) {
  const out = document.createDocumentFragment();
  const parts = text.split(new RegExp(`(${words.map(w => w.replace(/[.*+?^${}()|[\]\\]/g, '\\$&')).join('|')})`, 'i'));
  parts.forEach((part, i) => out.append(i % 2 ? Object.assign(document.createElement('mark'), { textContent: part }) : part));
  return out;
}
function search() {
  if (!index) return;
  const words = input.value.toLowerCase().split(/\s+/).filter(Boolean);
  const hits = !words.length ? [] : index.map(([href, page, heading, text]) => {
    const fields = [page, heading, text].map(f => f.toLowerCase());
    if (!words.every(w => fields.some(f => f.includes(w)))) return null;
    const score = words.reduce((sum, w) => sum + (fields[0].includes(w) ? 4 : 0) + (fields[1].includes(w) ? 8 : 0) + Math.min(3, fields[2].split(w).length - 1), 0);
    const at = Math.max(0, Math.min(...words.map(w => fields[2].indexOf(w)).filter(i => i >= 0), text.length) - 30);
    return { href, page, heading, score, text: (at && at < text.length ? '…' : '') + (at < text.length ? text.slice(at, at + 110) : text.slice(0, 110)) };
  }).filter(Boolean).sort((a, b) => b.score - a.score).slice(0, 30);
  status.textContent = words.length && !hits.length ? '沒有相符的結果' : '';
  list.replaceChildren(...hits.map(h => {
    const a = Object.assign(document.createElement('a'), { href: h.href });
    const where = Object.assign(document.createElement('small'), { textContent: h.heading === h.page ? '' : h.page });
    const text = document.createElement('span');
    text.append(marked(h.text, words));
    a.append(marked(h.heading, words), where, text);
    a.addEventListener('click', () => dialog.close());
    const li = document.createElement('li');
    li.append(a);
    return li;
  }));
}
$('.find').addEventListener('click', openSearch);
input.addEventListener('input', search);
addEventListener('keydown', e => {
  const typing = e.target.closest?.('input, textarea, [contenteditable]');
  if ((e.key === '/' && !typing) || (e.key.toLowerCase() === 'k' && (e.ctrlKey || e.metaKey))) { e.preventDefault(); openSearch(); }
});
dialog.addEventListener('keydown', e => {
  if (e.isComposing) return;
  const links = [...list.querySelectorAll('a')], at = links.indexOf(document.activeElement);
  if (e.key === 'Enter' && e.target === input) { e.preventDefault(); links[0]?.click(); }
  else if (e.key === 'ArrowDown' && links.length) { e.preventDefault(); links[Math.min(at + 1, links.length - 1)].focus(); }
  else if (e.key === 'ArrowUp' && at >= 0) { e.preventDefault(); (links[at - 1] ?? input).focus(); }
});
dialog.addEventListener('click', e => { if (e.target === dialog) dialog.close(); });
