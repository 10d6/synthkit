// Linked controls (API.md §5b): in a multi, one knob for a control in every
// voice. synth.json's "links" says which controls can be linked and which are
// linked when Link is first turned on. The layout keeps it:
//   "links": { "on": true, "params": { "lfo1.depth": 0.6, … } }   the shared values
//   "parts": [ { "unlinked": ["lfo1.depth"] }, … ]                 voices that opted out
// The engine sets the parts (Multi::setLayout); the page shows it three ways:
//   the Link button on the multi's tab turns it on and off;
//   the Linked bar under the tab has a knob per linked control, with a dot per
//     voice (filled: it follows; click to toggle) and × to stop linking it;
//   a voice's own control for a linked parameter is greyed under a cover
//     (click: unlink this voice, keeping its value), and an unlinked one has a
//     small badge in its corner (click: link it again, taking the shared value).
// Every change is one undo step, with the values it set in the voices.

// The layout's links, filled in.
function skLinkState(l) {
  const ln = (l && l.links) || {};
  return { on: !!ln.on, params: { ...(ln.params || {}) } };
}
const skUnlinked = (l, part) => ((l.parts || [])[part] || {}).unlinked || [];
const skFollows = (l, part, id) => !skUnlinked(l, part).includes(id);
// Sets whether `part` follows `id`, in place.
function skSetFollows(l, part, id, follow) {
  const pt = l.parts[part];
  if (!pt) return;
  const u = (pt.unlinked || []).filter((x) => x !== id);
  if (!follow) u.push(id);
  if (u.length) pt.unlinked = u; else delete pt.unlinked;
}

// The shared values as parameters for the kit's controls (like skLayoutModel,
// bus.js), with each linked parameter's own range, curve and text.
function skLinkModel(model) {
  const params = model.linkable.map((p, k) => ({ ...p, index: k, real: p.index }));
  const byId = new Map(params.map((p) => [p.id, p]));
  const P = (i) => (typeof i === "number" ? params[i] : byId.get(i));
  const listeners = new Map();
  const read = (l) => {
    const lp = skLinkState(l).params, o = {};
    for (const p of params) o[p.id] = typeof lp[p.id] === "number" ? lp[p.id] : model.getIn(model.part, p.id);
    return o;
  };
  let values = read(model.layout());
  const lm = {
    params,
    param: P,
    get: (i) => values[P(i).id],
    set(i, v) {
      const p = P(i);
      if (!p) return;
      v = model.fromNorm(p.real, model.toNorm(p.real, Number(v)));   // clamped and quantised as the parameter is
      if (v === values[p.id]) return;
      const l = model.layout(), ln = skLinkState(l);
      if (!(p.id in ln.params)) return;
      ln.params[p.id] = v;
      l.links = ln;
      model.setLayout(l, { label: `linked ${p.name}` });
    },
    norm: (i) => model.toNorm(P(i).real, lm.get(i)),
    toNorm: (i, v) => model.toNorm(P(i).real, v),
    fromNorm: (i, n) => model.fromNorm(P(i).real, n),
    setNorm: (i, n) => lm.set(i, lm.fromNorm(i, Math.min(1, Math.max(0, n)))),
    reset: (i) => lm.set(i, P(i).def),
    format: (i, v) => model.format(P(i).real, v === undefined ? lm.get(i) : v),
    parse: (i, text) => model.parse(P(i).real, text),
    gesture: (i, on) => { const h = model.history; if (!h) return; const t = "link:" + P(i).id; if (on) h.begin(t); else h.end(t); },
    on(i, fn) {
      const p = P(i);
      if (!p) return () => {};
      if (!listeners.has(p.index)) listeners.set(p.index, new Set());
      listeners.get(p.index).add(fn);
      return () => listeners.get(p.index).delete(fn);
    },
  };
  lm.destroy = model.onLayout((l) => {
    const now = read(l);
    for (const p of params)
      if (now[p.id] !== values[p.id]) { values[p.id] = now[p.id]; for (const fn of listeners.get(p.index) || []) fn(now[p.id], "layout"); }
    values = now;
  });
  return lm;
}

// The links' state and actions, and the covers on the voices' own controls.
class SkLinks {
  constructor(app) {
    this.app = app;
    this.model = app.model;
    this.ids = new Set(this.model.linkable.map((p) => p.id));
    this.ctls = new Set();
    this.model.onLayout(() => this.queue());
    this.model.onPart(() => this.queue());
  }

  // In a multi on its multi page (not a single voice).
  get shown() { const r = this.app.rack; return !!(r && r.isMulti()); }
  layout() { return this.model.layout(); }
  isOn() { return skLinkState(this.layout()).on; }
  name(id) { const p = this.model.param(id); return p ? p.name : id; }
  // For the selected voice: null (not linkable, or not a multi), "off" (not
  // linked), "linked" or "unlinked".
  state(id, part = this.model.part) {
    if (!this.ids.has(id) || !this.shown) return null;
    const l = this.layout(), ln = skLinkState(l);
    if (!ln.on || !(id in ln.params)) return "off";
    return skFollows(l, part, id) ? "linked" : "unlinked";
  }

  // ---- changes (each one undo step) ----------------------------------------------

  // On: the shared values start from the selected voice, and every voice that
  // follows takes them. The controls on the bar are the ones it had (it's
  // remembered while off), else synth.json's "default". Off: every voice keeps
  // what it has.
  setOn(on) {
    const m = this.model, l = this.layout(), ln = skLinkState(l);
    if (on) {
      const ids = Object.keys(ln.params).length ? Object.keys(ln.params) : m.linkDefaults;
      const params = {};
      for (const id of ids) params[id] = m.getIn(m.part, id);
      l.links = { on: true, params };
    } else {
      l.links = { ...ln, on: false };
    }
    m.setLayout(l, { label: on ? "turning Link on" : "turning Link off" });
  }
  // A control on the bar, starting from the selected voice's value, followed by every voice.
  add(id) {
    const m = this.model, l = this.layout(), ln = skLinkState(l);
    if (!this.ids.has(id) || id in ln.params) return;
    ln.params[id] = m.getIn(m.part, id);
    l.links = ln;
    (l.parts || []).forEach((_, p) => skSetFollows(l, p, id, true));
    m.setLayout(l, { label: `linking ${this.name(id)}` });
  }
  // Off the bar: every voice keeps the value it has.
  remove(id) {
    const l = this.layout(), ln = skLinkState(l);
    if (!(id in ln.params)) return;
    delete ln.params[id];
    l.links = ln;
    (l.parts || []).forEach((_, p) => skSetFollows(l, p, id, true));
    this.model.setLayout(l, { label: `unlinking ${this.name(id)}` });
  }
  // Unlinking keeps the voice's value; linking again takes the shared one.
  setFollows(part, id, follow) {
    const l = this.layout();
    if (!l.parts || !l.parts[part] || skFollows(l, part, id) === follow) return;
    skSetFollows(l, part, id, follow);
    this.model.setLayout(l, { label: `${follow ? "linking" : "unlinking"} ${this.name(id)} for voice ${part + 1}` });
  }

  // Right-click menu entries for a voice's control (app.paramMenu).
  menuItems(ctl) {
    const id = ctl.p.id, st = this.state(id), part = this.model.part;
    if (st === null || !this.isOn()) return [];
    if (st === "linked") return [{ label: "Unlink this voice", run: () => this.setFollows(part, id, false) }];
    if (st === "unlinked") return [{ label: "Link this voice again", run: () => this.setFollows(part, id, true) }];
    return [{ label: "Link across voices", run: () => this.add(id) }];
  }

  // ---- covers on the voices' controls ------------------------------------------------

  attach(ctl) {
    if (!this.ids.has(ctl.p.id)) return;
    this.ctls.add(ctl);
    this.apply(ctl);
  }
  queue() {
    if (this.pending) return;
    this.pending = true;
    queueMicrotask(() => { this.pending = false; for (const c of this.ctls) this.apply(c); });
  }
  apply(ctl) {
    const st = this.state(ctl.p.id), part = this.model.part, id = ctl.p.id;
    const linked = st === "linked", unlinked = st === "unlinked";
    if (ctl.linkState === st && ctl.linkPart === part) return;
    ctl.linkState = st;
    ctl.linkPart = part;
    ctl.root.classList.toggle("is-linked", linked);
    ctl.root.classList.toggle("is-unlinked", unlinked);
    for (const el of ctl.root.children) if (el !== ctl.linkCover && el !== ctl.linkBadge) el.inert = linked;
    if (linked && !ctl.linkCover) {
      ctl.linkCover = h("button", { type: "button", class: "link-cover",
        onclick: (e) => { e.stopPropagation(); this.setFollows(this.model.part, id, false); } },
        h("span", { class: "link-cover-icon" }, skIcon(SK_ICON.link, { size: 12 })),
        h("span", { class: "link-tip", text: "Click to unlink" }));
      ctl.linkCover.addEventListener("keydown", (e) => e.stopPropagation());
    }
    if (unlinked && !ctl.linkBadge) {
      ctl.linkBadge = h("button", { type: "button", class: "link-badge",
        onclick: (e) => { e.stopPropagation(); this.setFollows(this.model.part, id, true); } }, skIcon(SK_ICON.unlink, { size: 12 }));
      ctl.linkBadge.addEventListener("keydown", (e) => e.stopPropagation());
    }
    if (ctl.linkCover) {
      if (linked) {
        const t = `${ctl.label} is linked across voices (the Linked bar sets it). Click to unlink it for voice ${part + 1}.`;
        ctl.linkCover.title = t;
        ctl.linkCover.setAttribute("aria-label", t);
        if (!ctl.linkCover.isConnected) ctl.root.append(ctl.linkCover);
      } else ctl.linkCover.remove();
    }
    if (ctl.linkBadge) {
      if (unlinked) {
        const t = `${ctl.label} is unlinked for voice ${part + 1}. Click to link it again (it takes the shared value).`;
        ctl.linkBadge.title = t;
        ctl.linkBadge.setAttribute("aria-label", t);
        if (!ctl.linkBadge.isConnected) ctl.root.append(ctl.linkBadge);
      } else ctl.linkBadge.remove();
    }
  }
}

// The Linked bar, under the multi's tab while Link is on: a knob per linked
// control, the voices that follow it, and + Link a control.
class LinkBar {
  constructor(rack) {
    this.rack = rack;
    this.app = rack.app;
    this.model = rack.model;
    this.links = rack.app.links;
    this.lm = skLinkModel(this.model);
    this.la = skLayoutApp(this.app, this.lm);
    this.items = h("div", { class: "link-items" });
    this.addSel = h("select", { class: "voice-sel link-add", "aria-label": "Link a control across the voices", onchange: () => this.pickAdd() });
    this.addSel.addEventListener("keydown", (e) => e.stopPropagation());
    this.root = h("section", { class: "link-bar", "aria-label": "Linked controls" },
      h("div", { class: "link-head" },
        h("h2", { class: "link-title" }, skIcon(SK_ICON.link, { size: 14 }), h("span", { text: "Linked" }),
          skInfoButton("Each knob here sets that control in every voice that follows it: the filled dots, one per voice. Click a dot, or the cover on the voice's own control, to unlink that voice (it keeps its value); the badge on its control, or the dot again, links it back. × stops linking the control. Link on the multi's tab turns all of it off. A voice's own modulation (its mod matrix) still moves a linked control in that voice, on top of the shared value: its dot has a ring.", "Linked")),
        h("p", { class: "link-note", text: "One knob for every voice that follows it. A ringed dot: that voice also modulates it." })),
      this.items, h("div", { class: "link-add-box" }, this.addSel));
    this.ctls = [];
    this.key = "";
    // Routes in a voice's matrix to a linked control still move it there, on
    // top of the shared value: its dot gets a ring.
    const unsubs = [this.model.onLayout(() => this.render()), this.model.onMod(() => this.render()), this.model.onPart(() => this.render())];
    this.unsub = () => unsubs.forEach((u) => u());
    this.render();
  }

  // Rebuilds when what's on the bar, or who follows it, changed; values move on their own.
  render() {
    const l = this.model.layout(), ln = skLinkState(l), n = (l.parts || []).length;
    this.root.hidden = !ln.on;
    const ids = this.model.linkable.map((p) => p.id).filter((id) => id in ln.params);
    const mods = ln.on ? this.modulation(n, ids) : [];
    const key = JSON.stringify([ln.on, ids, n, (l.parts || []).map((pt) => pt.unlinked || []), mods]);
    if (key === this.key) return;
    this.key = key;
    for (const c of this.ctls) c.unsub();
    this.ctls = [];
    this.items.textContent = "";
    if (!ids.length) this.items.append(h("p", { class: "link-empty", text: "Nothing is linked yet. Add a control, or right-click one on a voice's page." }));
    for (const id of ids) {
      const p = this.lm.param(id);
      const ctl = makeControl(this.la, p, { size: "small", type: p.type === "choice" ? "menu" : undefined, label: p.name });
      this.ctls.push(ctl);
      const dots = h("div", { class: "link-dots", role: "group", "aria-label": `Voices that follow ${p.name}` });
      for (let v = 0; v < n; v++) {
        const follows = skFollows(l, v, id), name = this.model.nameOf(v) || `Voice ${v + 1}`, by = (mods[v] || {})[id];
        const t = `${name} (voice ${v + 1}) ${follows ? "follows" : "doesn't follow"} ${p.name}` +
          (by ? `, and its own modulation moves it (${by.join(", ")})` : "") + `. Click to ${follows ? "unlink" : "link"} it.`;
        dots.append(h("button", { type: "button", class: "link-dot" + (follows ? " is-on" : "") + (by ? " is-mod" : ""), style: `--part:${skPartColor(v)}`, title: t, "aria-label": t,
          "aria-pressed": String(follows), onclick: () => this.links.setFollows(v, id, !follows) }));
      }
      const rm = h("button", { type: "button", class: "btn btn-quiet btn-icon link-remove", title: `Stop linking ${p.name} (every voice keeps its value)`,
        "aria-label": `Stop linking ${p.name}`, onclick: () => this.links.remove(id) }, skIcon(SK_ICON.close, { size: 12 }));
      this.items.append(h("div", { class: "link-item" + (ctl.kind() === "menu" ? " is-menu" : ""), "data-link": id }, rm, ctl.root, dots));
    }
    const rest = this.model.linkable.filter((p) => !(p.id in ln.params));
    this.addSel.textContent = "";
    this.addSel.append(h("option", { value: "", text: rest.length ? "+ Link a control…" : "Every control that can be linked is" }),
      ...rest.map((p) => h("option", { value: p.id, text: p.name })));
    this.addSel.value = "";
    this.addSel.disabled = !rest.length;
  }
  // Per voice: the linked controls its own routes reach, and from which sources.
  modulation(n, ids) {
    const m = this.model, want = new Set(ids), out = [];
    const srcName = (id) => { const s = m.mod.sources.find((x) => x.id === id); return s ? s.name : id; };
    for (let v = 0; v < n; v++) {
      const o = {};
      for (const r of m.routesOf(v)) {
        if (!want.has(r.dst) || !r.amt) continue;
        const name = srcName(r.src);
        (o[r.dst] = o[r.dst] || []).includes(name) || o[r.dst].push(name);
      }
      out.push(o);
    }
    return out;
  }
  pickAdd() {
    const id = this.addSel.value;
    this.addSel.value = "";
    if (id) this.links.add(id);
  }
  destroy() { this.unsub(); for (const c of this.ctls) c.unsub(); if (this.lm.destroy) this.lm.destroy(); }
}
