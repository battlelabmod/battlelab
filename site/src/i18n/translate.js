// Runs only while build.py prerenders a translated page (never shipped): swaps the finished English page's text for the
// language file's. window.__TR = { strings, keep, base, pages } (build.py tr_page()).
// A text unit is an element with words of its own; tags inside it become numbers, so a key reads
//   "Join the <1>Discord</1> to hear more"  and the translation may move <1>...</1> but must keep it.
// <2/> is something never translated (a key cap, a code, a number). translate="no" skips a whole element.
(() => {
  const { strings: S, keep, base, pages } = window.__TR;
  const missing = new Set(), bad = new Set();
  const WORDS = /[A-Za-z]{2}/;
  const opaque = e => /^(KBD|CODE|SCRIPT|STYLE)$/.test(e.tagName) || e.getAttribute("translate") === "no" || !WORDS.test(e.textContent);
  const look = k => {
    if (Object.hasOwn(S, k)) return S[k];
    if (WORDS.test(k.replace(/<[^>]*>/g, "").replace(/@[A-Z0-9]+@/g, "")) && !keep.includes(k)) missing.add(k);
    return null;
  };
  function unit(el) {
    let nodes = [...el.childNodes], lead = [];
    // Numbers and icons before the text ("1.2" in a heading) are not part of the key.
    while (nodes.length && (nodes[0].nodeType === 8 || (nodes[0].nodeType === 3 && !nodes[0].data.trim()) || (nodes[0].nodeType === 1 && opaque(nodes[0])))) lead.push(nodes.shift());
    const els = [];
    const ser = ns => ns.map(n => {
      if (n.nodeType === 3) return n.data;
      if (n.nodeType !== 1) return "";
      const i = els.push(n);
      return opaque(n) ? `<${i}/>` : `<${i}>${ser([...n.childNodes])}</${i}>`;
    }).join("");
    const key = ser(nodes).replace(/\s+/g, " ").trim();
    const t = look(key);
    if (t === null) return;
    const tags = s => (s.match(/<\/?\d+\/?>/g) || []).sort().join();
    if (tags(t) !== tags(key)) { bad.add(key); return; }
    nodes.forEach(n => n.remove());
    const stack = [el];
    for (const part of t.split(/(<\/?\d+\/?>)/)) {
      const m = /^<(\/?)(\d+)(\/?)>$/.exec(part), top = stack[stack.length - 1];
      if (!m) { if (part) top.append(part); continue; }
      if (m[1]) { stack.pop(); continue; }
      const e = els[m[2] - 1];
      if (!m[3]) e.textContent = "";
      top.append(e);
      if (!m[3]) stack.push(e);
    }
  }
  (function walk(el) {
    if (opaque(el)) return;
    if ([...el.childNodes].some(n => n.nodeType === 3 && WORDS.test(n.data))) unit(el);
    else [...el.children].forEach(walk);
  })(document.body);

  document.body.querySelectorAll("[aria-label], [alt]").forEach(e => {
    if (e.closest('[translate="no"]')) return;
    for (const a of ["aria-label", "alt"]) {
      const v = e.getAttribute(a);
      if (!v) continue;
      const m = /^(Play:|Open full size:) (.*)$/.exec(v);
      const t = m ? [look(m[1]), look(m[2])] : [look(v)];
      if (!t.includes(null)) e.setAttribute(a, t.join(" "));
    }
  });
  // Links go to the translated page where there is one; the rest say they are English.
  document.body.querySelectorAll('a[href^="/"]').forEach(a => {
    if (a.closest('[translate="no"]')) return;
    const [, path, hash] = /^([^#]*)(.*)$/.exec(a.getAttribute("href"));
    if (pages.includes(path)) a.setAttribute("href", base + path + hash);
    else if (path.endsWith("/")) a.hreflang = "en";
  });
  const out = document.createElement("script");
  out.type = "application/json"; out.id = "tr-report";
  out.textContent = JSON.stringify({ missing: [...missing], bad: [...bad] }).replace(/</g, "\\u003c");
  document.body.append(out);
})();
