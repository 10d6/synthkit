// Recording automation (API.md §4b, PAGE.md §10). One curve at
// a time can be armed. From then on, with a key's sequence playing, its own
// control, the bend wheel or the mod wheel takes the curve over: the synth
// plays what the hand does and reports each move at the step it was heard
// (core/src/take.h), so the timing doesn't depend on this page. Here the
// moves become a curve, written when the take ends as one undo step.

const SK_TAKE = { start: 0, move: 1, end: 2, tolerance: 0.018, settle: 450 };

class SkAutoRecorder {
  constructor(auto) {
    this.auto = auto; this.app = auto.app; this.m = auto.m;
    this.armed = 0;       // the curve (its id), of part this.part
    this.part = 0;
    this.sent = "";
    this.bankId = "";     // whose curve it is: the sequencer's or the arpeggiator's
    this.take = null;     // { id, pattern, ev: [[step, value], …] } while one is under way
    this.hand = null;     // { i, v }: the control that's moving the curve, and where it's held
    this.app.audio.onAutoMoves = (list) => this.moves(list);
    this.m.taker = this;  // (model.js hands over a control moved by hand)
    this.m.onPart(() => this.arm(0));
    this.m.onPatch(() => this.arm(0));
    // An engine that outlived its window, or a page that was reloaded.
    if (this.app.host) for (let p = 0; p < (this.m.multi ? this.m.maxParts : 1); p++) this.app.audio.send({ t: "autoArm", layer: 0, p });
  }

  arm(id) {
    if (id === this.armed) return;
    if (this.armed) this.app.audio.send({ t: "autoArm", layer: 0, p: this.part });
    this.letGo();
    this.armed = id; this.part = this.m.part || 0; this.sent = ""; if (id) this.bankId = this.auto.panel.bankId();
    if (id) {
      const l = this.auto.layer(id);
      this.auto.open = id; this.auto.sel = -1;
      if (l.paused) this.auto.resume(id);
      if (l.on === false) this.auto.change(id, { on: true });
    }
    this.auto.build();
  }
  // Tells the synth what's armed and what the wheels do to it, if that changed.
  // The wheels cover the curve's height (for a pitch, the Wheel range): at rest, bend is no change (or the
  // knob), and mod starts from there or from the bottom.
  sync(again = false) {
    const l = this.armed && this.auto.layer(this.armed);
    if (this.armed && !l) { this.arm(0); return; }
    if (!l) return;
    const a = this.auto, span = a.isPitch(l) ? a.reachOf(l) : 1, centred = a.centred(l), p = l.target && this.m.param(l.target);
    const msg = { t: "autoArm", layer: l.id, p: this.part, low: centred ? -span : 0, mid: centred ? 0 : a.knob(l), high: span, modLow: 0, step: this.grain(l, p) };
    const text = JSON.stringify(msg);
    if (text === this.sent && !again) return;
    this.sent = text;
    this.app.audio.send(msg);
  }
  // The steps its values come in: snapped pitches, or a control with choices.
  grain(l, p = l.target && this.m.param(l.target)) {
    if (this.auto.snaps(l)) return 1;
    return p && !this.auto.isPitch(l) && !this.auto.isAdd(l) && p.type !== "float" && p.max > p.min ? (p.step || 1) / (p.max - p.min) : 0;
  }

  // ---- a control moved by hand (from model.js) -------------------------------------
  wants(p) { const l = this.armed && this.auto.layer(this.armed); return l && l.target === p.id && this.auto.lanes.length ? l : null; }
  // True if the curve took it: the control's own value stays where it was.
  set(p, v, source) {
    if (source !== "ui" && source !== "midi") return false;
    const l = this.wants(p);
    if (!l) return false;
    const a = this.auto, base = this.m.get(p.index);
    let y;
    if (a.isPitch(l)) y = (a.isAdd(l) ? v - base : v) * (l.snap === "scale" ? a.scaleSize() / 12 : 1);
    else y = a.isAdd(l) ? this.m.toNorm(p.index, v) - this.m.norm(p.index) : this.m.toNorm(p.index, v);
    this.hand = { i: p.index, v };
    this.show(p.index, v);
    this.sync();
    this.app.audio.send({ t: "autoTouch", v: y, on: true, p: this.part });
    clearTimeout(this.timer);
    // The mouse wheel and arrow keys don't say when they're done. (A MIDI
    // knob doesn't either, but it stays where it's put: see takeAdvance.)
    if (source === "ui" && !this.held) this.timer = setTimeout(() => this.letGo(), SK_TAKE.settle);
    return true;
  }
  // The start and end of a drag. True if the DAW shouldn't hear of it.
  gesture(p, on) {
    if (on) {
      this.held = p.index;
      if (!this.wants(p)) return false;
      this.quiet = p.index;
      return true;
    }
    if (this.held === p.index) { this.held = undefined; if (this.hand && this.hand.i === p.index) this.letGo(); }
    const quiet = this.quiet === p.index;
    if (quiet) this.quiet = undefined;
    return quiet;
  }
  letGo() {
    clearTimeout(this.timer);
    if (!this.hand) return;
    const { i } = this.hand;
    this.hand = null;
    this.app.audio.send({ t: "autoTouch", v: 0, on: false, p: this.part });
    this.show(i, this.m.get(i));
  }
  show(i, v) { for (const c of this.app.controls) if (c.p.index === i) c.update(v); }

  // ---- what the synth heard -----------------------------------------------------------
  moves(list) {
    for (const [part, kind, id, pattern, x, y] of list) {
      if (part !== this.part) continue;
      if (kind === SK_TAKE.start) this.take = { id, pattern, ev: [[x, y]] };
      const T = this.take;
      if (!T || T.id !== id) continue;
      if (kind === SK_TAKE.move) T.ev.push([x, y]);
      if (kind === SK_TAKE.end) { T.ev.push([x, y]); this.take = null; this.finish(T); }
    }
    this.preview();
  }
  preview() {
    const a = this.auto, T = this.take, st = T && a.strips.get(T.id);
    if (this.was !== (T ? T.id : 0)) { this.was = T ? T.id : 0; for (const s of a.strips.values()) s.root.classList.toggle("is-recording", s.l.id === this.was); a.sync(); }
    if (!st || T.pattern !== a.panel.index() || (a.drag && a.drag.st === st)) return;
    a.draw(st, this.curve(T, st.l, a.viewPoints(st.l)));
  }
  finish(T) {
    const a = this.auto, l = T.pattern >= 0 && this.bankId === a.panel.bankId() && this.part === (this.m.part || 0) && a.layer(T.id);
    // A MIDI knob: whatever it does next is a new take.
    if (this.hand && this.held === undefined) { const { i } = this.hand; this.hand = null; clearTimeout(this.timer); this.show(i, this.m.get(i)); }
    if (l) {
      const pts = this.curve(T, l, a.points(l.id, a.bank(), T.pattern).map((p) => [p[0], a.toV(l, p[1]), p[2], p[3]]));
      const write = () => a.writePoints(l.id, pts.map((p) => [p[0], a.fromV(l, p[1]), p[2], p[3] || 0]), T.pattern);
      a.sel = -1;
      if (this.m.history) this.m.history.batch("recording automation", write); else write();
    }
    this.app.audio.send({ t: "autoWritten", p: this.part });
  }
  // The curve with a take in it. The steps count on from the loop it began
  // in; where it went round more than once, the last time counts.
  curve(T, l, base) {
    const a = this.auto, L = l.length || a.panel.stepsOf(T.pattern), grain = this.grain(l), held = grain > 0, step = SK_AUTO.step;
    const up = (y) => (a.isPitch(l) || a.isAdd(l) || a.isWheel(l) || !l.target ? a.toV(l, y) : y);   // (Set comes as knob travel, which is up the editor)
    // The synth reports the hand's place every 20 ms as well as its moves. While
    // it moves, a repeat in between would draw a stair: only a real stop counts.
    const stops = (i) => { let n = 0; while (i - n > 0 && T.ev[i - n - 1][1] === T.ev[i][1]) n++; return n; };
    let ev = T.ev.filter((p, i, all) => !i || i === all.length - 1 || all[i - 1][1] !== p[1] || (all[i + 1][1] !== p[1] && stops(i) > 4)).map(([x, y]) => [x, up(y)]);
    if (held) {
      // Levels change on the grid, as if drawn; passing through on the way to
      // a pitch leaves nothing behind.
      const g = a.grid, on = (x) => (g ? Math.round(x / g) * g : x), out = [];
      for (const [x, v] of ev) { const q = on(x), last = out[out.length - 1]; if (last && last[0] >= q - 1e-6) last[1] = v; else if (!last || last[1] !== v) out.push([q, v]); }
      const end = on(ev[ev.length - 1][0]);
      if (out.length > 1 && out[out.length - 1][0] >= end - 1e-6) out.pop();
      ev = [...out, [Math.max(end, out[0][0] + (g || 0.05)), out[out.length - 1][1]]];
    }
    const x0 = ev[0][0], x1 = ev[ev.length - 1][0];
    const at = (x) => {
      let i = 0;
      while (i + 1 < ev.length && ev[i + 1][0] <= x + 1e-9) i++;
      const p = ev[i], q = ev[i + 1];
      return held || !q || q[0] - p[0] < 1e-6 ? p[1] : p[1] + ((q[1] - p[1]) * (x - p[0])) / (q[0] - p[0]);
    };
    let pts = base.length ? base.map((p) => p.slice()) : [[0, a.snapV(l, a.neutral(l)), step, 0]];
    for (let k = Math.max(Math.floor(x0 / L), Math.ceil(x1 / L - 1e-6) - 2); k * L < x1 - 1e-6; k++) {
      const from = Math.max(x0, k * L), to = Math.min(x1, (k + 1) * L);
      if (to - from < 0.02) continue;
      let ins = [[from, at(from)], ...ev.filter((p) => p[0] > from + 1e-4 && p[0] < to - 1e-4), ...(held ? [] : [[to, at(to - 1e-6)]])].map((p) => [p[0] - k * L, p[1], held ? step : 0, 0]);
      ins = skAutoSimplify(ins, 1, SK_TAKE.tolerance);
      pts = skAutoSplice(pts, from - k * L, to - k * L, ins, L);
    }
    for (let t = SK_TAKE.tolerance; pts.length > SK_AUTO.maxPoints && t < 0.3; t *= 1.5) pts = skAutoSimplify(pts, 1, t);
    return pts;
  }
}
