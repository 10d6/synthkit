// The shared effects bus (API.md §5b): one room that every voice of a multi
// sends to. Its settings and each voice's send live in the multi's layout
// ("bus", and "send" / "fx" on each part), not in any patch, so the kit's
// controls reach them through a small model over the layout (skLayoutModel).
// The Room panel sits at the top of the rack, under Layers and splits; each
// voice strip has a Send knob and an Own button (its own effects, not the room).

const SK_BUS_DEFAULTS = { on: false, space: "Hall", level: -6, decay: 1, size: 1, damping: 50, predelay: 0, lowCut: 20, highCut: 20000 };
const SK_SEND_OFF = -40;   // a send or level at the knob's bottom is off (-120 in the layout)

function skBus(l) { return { ...SK_BUS_DEFAULTS, ...((l && l.bus) || {}) }; }

// Formats for the specs below.
const skFmt = {
  db: (v) => (v <= SK_SEND_OFF ? "Off" : `${v > 0 ? "+" : v < 0 ? "−" : ""}${Math.abs(v).toFixed(1)} dB`),
  pct: (v) => `${Math.round(v * 100)} %`,
  num: (unit) => (v) => `${Math.round(v)}${unit}`,
  hz: (v) => (v >= 1000 ? `${(v / 1000).toFixed(v >= 10000 ? 0 : 1)} kHz` : `${Math.round(v)} Hz`),
};

// A model the kit's controls (controls.js) can use, over values kept in the
// layout. specs: [{ id, name, type ("float" | "choice" | "toggle"), min, max,
// def, log?, choices?, format?, info? }]; read(layout) → { id: value };
// write(layout, id, value) changes the layout in place.
function skLayoutModel(model, specs, read, write) {
  const params = specs.map((s, index) => ({ step: 0, unit: "", ...s, index }));
  const byId = new Map(params.map((p) => [p.id, p]));
  const listeners = new Map();
  const P = (i) => (typeof i === "number" ? params[i] : byId.get(i));
  let values = read(model.layout());
  const toNorm = (i, v) => {
    const p = P(i);
    if (p.max === p.min) return 0;
    const c = Math.min(p.max, Math.max(p.min, v));
    return p.log ? Math.log(c / p.min) / Math.log(p.max / p.min) : (c - p.min) / (p.max - p.min);
  };
  const fromNorm = (i, n) => {
    const p = P(i);
    n = Math.min(1, Math.max(0, n));
    let v = p.log ? p.min * Math.pow(p.max / p.min, n) : p.min + (p.max - p.min) * n;
    if (p.type !== "float") v = Math.round(v);
    return v;
  };
  const lm = {
    params,
    param: P,
    get: (i) => values[P(i).id],
    set(i, v) {
      const p = P(i);
      if (!p) return;
      v = Math.min(p.max, Math.max(p.min, Number(v)));
      if (p.type !== "float") v = Math.round(v);
      if (v === values[p.id]) return;
      const l = model.layout();
      write(l, p.id, v);
      model.setLayout(l);
    },
    norm: (i) => toNorm(i, lm.get(i)),
    toNorm,
    fromNorm,
    setNorm: (i, n) => lm.set(i, fromNorm(i, n)),
    reset: (i) => lm.set(i, P(i).def),
    format: (i, v) => { const p = P(i); if (v === undefined) v = lm.get(i); return p.format ? p.format(v) : p.choices ? p.choices[Math.round(v - p.min)] : String(v); },
    parse: (i, text) => {
      const t = String(text).trim().replace("−", "-");
      if (/^off$/i.test(t)) return P(i).min;
      let v = parseFloat(t);
      if (!Number.isFinite(v)) return null;
      if (/k\s*hz$/i.test(t)) v *= 1000;
      if (/%$/.test(t) && P(i).format === skFmt.pct) v /= 100;
      return v;
    },
    gesture: (i, on) => { const h = model.history; if (!h) return; const t = "layout:" + P(i).id; if (on) h.begin(t); else h.end(t); },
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

// The bus's settings as parameters.
function skBusModel(model) {
  const spaces = model.info.spaces || ["Room", "Chamber", "Hall", "Cathedral", "Plate"];
  const specs = [
    { id: "on", name: "Room", type: "toggle", min: 0, max: 1, def: 0, info: "Turn the shared room on: every voice sends to it at its Send level, unless the voice plays through its own effects (Own)." },
    { id: "space", name: "Space", type: "choice", min: 0, max: spaces.length - 1, def: Math.max(0, spaces.indexOf("Hall")), choices: spaces },
    { id: "level", name: "Level", type: "float", min: SK_SEND_OFF, max: 6, def: -6, format: skFmt.db, info: "How loud the room is." },
    { id: "decay", name: "Decay", type: "float", min: 0.25, max: 4, def: 1, log: true, format: skFmt.pct, info: "How long the room rings, against the space's own time." },
    { id: "size", name: "Size", type: "float", min: 0.5, max: 2, def: 1, log: true, format: skFmt.pct },
    { id: "damping", name: "Damping", type: "float", min: 0, max: 100, def: 50, format: skFmt.num(" %"), info: "How quickly the treble dies away." },
    { id: "predelay", name: "Pre-delay", type: "float", min: 0, max: 200, def: 0, format: skFmt.num(" ms") },
    { id: "lowCut", name: "Low cut", type: "float", min: 20, max: 2000, def: 20, log: true, format: skFmt.hz },
    { id: "highCut", name: "High cut", type: "float", min: 1000, max: 20000, def: 20000, log: true, format: skFmt.hz },
  ];
  const read = (l) => {
    const b = skBus(l);
    const space = typeof b.space === "number" ? b.space : Math.max(0, spaces.indexOf(b.space));
    return { on: b.on ? 1 : 0, space, level: Math.max(SK_SEND_OFF, b.level), decay: b.decay, size: b.size, damping: b.damping,
      predelay: b.predelay, lowCut: b.lowCut, highCut: b.highCut };
  };
  const write = (l, id, v) => {
    const b = skBus(l);
    if (id === "on") b.on = v >= 0.5;
    else if (id === "space") b.space = spaces[v] || "Hall";
    else if (id === "level") b.level = v <= SK_SEND_OFF ? -120 : v;
    else b[id] = v;
    l.bus = b;
  };
  return skLayoutModel(model, specs, read, write);
}

// One voice's send, for its strip.
function skSendModel(model, part) {
  const specs = [{ id: "send", name: "Send", type: "float", min: SK_SEND_OFF, max: 6, def: 0, format: skFmt.db,
    info: "How much of this voice goes to the shared room (after its volume and pan)." }];
  const read = (l) => {
    const pt = (l.parts || [])[part] || {};
    return { send: Math.max(SK_SEND_OFF, typeof pt.send === "number" ? pt.send : 0) };
  };
  const write = (l, id, v) => {
    const pt = l.parts[part];
    if (!pt) return;
    if (v === 0) delete pt.send; else pt.send = v <= SK_SEND_OFF ? -120 : v;
  };
  return skLayoutModel(model, specs, read, write);
}

// An app for controls built on a layout model: no MIDI learn or Modulate…
// menu, no greying out (as a voice strip's controls).
function skLayoutApp(app, lm) {
  const a = Object.create(app);
  a.model = lm;
  a.enable = null;
  a.links = null;
  a.paramMenu = () => {};
  a.paramInfo = Object.fromEntries(lm.params.filter((p) => p.info).map((p) => [p.id, p.info]));
  return a;
}

// The Room panel: the shared bus's settings, collapsible like Layers and
// splits (open or closed is the layout's "ui": {"roomOpen"}).
class RoomPanel {
  // popover: shown in the multi tab's FX popover (rack.js), always open, without its own title.
  constructor(app, { popover = false } = {}) {
    this.app = app;
    this.popover = popover;
    this.model = app.model;
    this.lm = skBusModel(this.model);
    const la = skLayoutApp(app, this.lm);
    const ctl = (id, Kind, extra = {}) => new Kind(la, this.lm.param(id), { size: "small", ...extra }).root;
    this.body = h("div", { class: "panel-body room-body", id: "sk-room-body" },
      h("div", { class: "room-ctls" },
        ctl("on", Toggle, { label: "On" }), ctl("space", Menu), ctl("level", Knob), ctl("decay", Knob), ctl("size", Knob),
        ctl("damping", Knob), ctl("predelay", Knob), ctl("lowCut", Knob), ctl("highCut", Knob)));
    this.toggle = h("button", { type: "button", class: "panel-toggle", "aria-controls": this.body.id, onclick: () => this.setOpen(!this.open) },
      SK_CHEVRON(), h("span", { text: "Room" }), h("span", { class: "room-state" }));
    const title = h("h2", { class: "panel-title" }, this.toggle,
      skInfoButton("A room every voice plays into, instead of a reverb per voice: one space, one cost. Each voice's Send sets how much of it goes in; a voice set to Own keeps its own effects and skips the room.", "Room"));
    title.addEventListener("click", (e) => { if (!e.target.closest(".panel-toggle, .info-btn")) this.setOpen(!this.open); });
    this.root = h("section", { class: "panel is-wide is-collapsible room", id: "sk-room", "aria-label": "Room: the voices' shared reverb" }, title, this.body);
    this.model.onLayout(() => this.render());
    this.render();
  }

  get open() { if (this.popover) return true; const ui = this.model.layout().ui || {}; return ui.roomOpen !== false; }
  setOpen(open) {
    const l = this.model.layout();
    l.ui = { ...(l.ui || {}), roomOpen: !!open };
    this.model.setLayout(l, { record: false });
  }
  render() {
    const l = this.model.layout(), b = skBus(l), open = this.open;
    this.body.hidden = !open;
    this.root.classList.toggle("is-collapsed", !open);
    this.root.classList.toggle("is-on", !!b.on);
    this.toggle.setAttribute("aria-expanded", String(open));
    this.toggle.querySelector(".room-state").textContent = b.on ? ` · ${b.space}` : " · off";
  }
}
