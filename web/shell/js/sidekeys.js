// The piano down the left of the piano roll and the pitch curves (PAGE.md §10):
// which key each row is, counted from the key being held, drawn and coloured
// like the keyboard on screen, and lit as notes play. Also the small label that
// follows the pointer in both editors.

// The key `row` rows from `key`: semitones or, scaled, steps of the scale being
// played (scaleRow in the engine).
function skRowKey(model, key, row, scaled) {
  const s = scaled && row ? skScaleNow(model) : null;
  if (!s || !s.scale.notes.length) return key + row;
  const { keys, notes } = s.scale, rel = key - 60 - s.root, k = rel - Math.floor(rel / keys) * keys;
  let at = 0;
  notes.forEach(([n], i) => { if (n <= k) at = i; });
  const t = at + row, p = Math.floor(t / notes.length);
  return key - k + p * keys + notes[t - p * notes.length][0];
}
// How the keyboard shows a key: black or white, and in blue where the octave
// starts (the scale's root; C without one).
function skKeyLook(model, n) {
  const s = skScaleNow(model), rooted = s && !skIsPiano(s);
  return { black: SK_BLACK.has(((n % 12) + 12) % 12), root: rooted ? skScaleKey(s, n).root : ((n % 12) + 12) % 12 === 0 };
}
// The class of a row across the editor: shaded as its key is.
function skRowClass(model, n) { const k = skKeyLook(model, n); return "key-row" + (k.black ? " is-black" : "") + (k.root ? " is-root" : ""); }

// rows: [{ id, note, y, h }] from the top down. held: the row of the key being
// held. Returns the drawing and each row's key, to light with .is-lit.
function skSideKeys(model, rows, x, w, held) {
  const g = svg("g", { class: "side-keys" }), els = new Map(), mid = x + w * 0.62, blacks = [], names = [];
  rows.forEach((r, i) => {
    const look = skKeyLook(model, r.note), cls = `side-key ${look.black ? "is-black" : "is-white"}${look.root ? " is-root" : ""}`;
    if (look.black) {
      // Between the white keys either side, whose fronts meet under it.
      g.append(svg("rect", { class: "side-key-gap", x, y: r.y, width: w, height: r.h }));
      const el = svg("rect", { class: cls, x, y: r.y + 0.5, width: mid - x, height: r.h - 1, rx: 1.5 });
      blacks.push(el); els.set(r.id, el);
    } else {
      const next = (o, step) => (o && o.note - r.note === step && skKeyLook(model, o.note).black ? o.h / 2 : 0);
      const up = next(rows[i - 1], 1), down = next(rows[i + 1], -1);
      const el = svg("path", { class: cls, d: `M${x} ${r.y}H${mid}V${r.y - up}H${x + w}V${r.y + r.h + down}H${mid}V${r.y + r.h}H${x}Z` });
      names.push(el); els.set(r.id, el);
    }
  });
  g.append(...names, ...blacks);
  for (const r of rows) {
    const look = skKeyLook(model, r.note), here = r.id === held;
    if (here) g.append(svg("rect", { class: "side-key-held", x: x - 4, y: r.y, width: 3, height: r.h }));
    if ((!look.root && !here) || r.h < 9 || r.note < 0) continue;
    const t = svg("text", { class: "side-key-name" + (look.black ? " on-black" : "") + (here ? " is-held" : ""), x: look.black ? x + 3 : x + w - 3, y: r.y + r.h / 2 + 3.3, "text-anchor": look.black ? "start" : "end" });
    t.textContent = skNoteName(r.note);
    els.get(r.id).keyName = t;
    g.append(t);
  }
  return { g, els };
}
// Lights the rows in `ids`, and only those.
function skLightKeys(els, ids) { for (const [id, el] of els) {
  const on = ids.has(id);
  if (el.classList.contains("is-lit") === on) continue;
  el.classList.toggle("is-lit", on);
  if (el.keyName) el.keyName.classList.toggle("is-lit", on);
} }

// A label by the pointer, kept inside W × H.
function skTipAt(g, text, x, y, x0, W, H) {
  const t = svg("text", { class: "auto-tip-text", x: 0, y: 0 });
  t.textContent = text;
  const back = svg("rect", { class: "auto-tip", x: 0, y: 0, width: 10, height: 18, rx: 4 });
  g.append(back, t);
  const w = (t.getComputedTextLength ? t.getComputedTextLength() : text.length * 6) + 12;
  const tx = Math.max(x0, Math.min(W - w - 4, x + 14)), ty = Math.min(H - 20, Math.max(2, y - 30));
  back.setAttribute("x", tx); back.setAttribute("y", ty); back.setAttribute("width", w);
  t.setAttribute("x", tx + 6); t.setAttribute("y", ty + 12.5);
}
