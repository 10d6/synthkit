// AudioWorklet processor: runs the synth. Receives MIDI, parameter changes and
// patches from the page; sends back meters and a scope trace.
const SCOPE = 1024;

class SynthkitProcessor extends AudioWorkletProcessor {
  constructor(options) {
    super();
    const o = options.processorOptions || {};
    this.log = (m) => this.port.postMessage({ t: "log", msg: m });
    let memory = null;
    const mod = new WebAssembly.Module(o.wasm);
    const inst = new WebAssembly.Instance(mod, skImports(() => memory, this.log));
    memory = inst.exports.memory;
    this.w = new SkWasm(inst);
    this.x = this.w.x;
    if (o.pack) {   // the sample pack (API.md §5c), before prepare
      const at = this.x.sk_pack_alloc(o.pack.byteLength);
      if (!at) throw new Error("not enough memory for the samples");
      new Uint8Array(memory.buffer, at, o.pack.byteLength).set(new Uint8Array(o.pack));
    }
    // Load the sound before prepare, so parameters start at their values
    // instead of gliding there from the defaults.
    // (The patch includes the mod matrix and shapes.)
    if (o.multi) this.w.withStrings([o.multi], (p) => this.x.sk_multi_load(p));
    else if (o.patch) this.w.withStrings([o.patch], (p) => this.x.sk_load_patch(p));
    for (const [id, json] of Object.entries(o.custom || {})) this.w.withStrings([id, json], (a, b) => this.x.sk_set_custom(a, b));
    this.part = this.x.sk_select_part(o.part || 0);   // the part edits go to (a multi's selected part)
    this.block = 128;
    this.click = !!o.separateClick;   // the metronome on its own output, so a recording leaves it out
    this.x.sk_separate_click(this.click ? 1 : 0);
    this.x.sk_prepare(sampleRate, this.block);
    // The metronome (API.md §7), for offline renders; live, the page sends it.
    const mt = o.metronome;
    if (mt) this.x.sk_set_metronome(mt.on === false ? 0 : 1, mt.sound | 0, Number.isFinite(mt.volume) ? mt.volume : -6, mt.accent === false ? 0 : 1);
    this.meterCount = this.x.sk_mod_meter_count();
    this.clockCorr = 0;  // beats still to absorb when following MIDI clock

    const tr = o.transport || {};
    this.bpm = tr.bpm || 120;
    this.playing = !!tr.playing;
    this.num = tr.num || 4;
    this.den = tr.den || 4;
    this.beat = 0;
    this.source = tr.source === "midi" ? 1 : 0;   // the page's tempo controls, or MIDI clock

    this.queue = [];                   // live MIDI: [status, d1, d2]
    this.schedule = o.schedule || [];  // offline renders: {sample, d | m | b}
    this.si = 0;
    this.pos = 0;
    this.scope = new Float32Array(SCOPE);
    this.scopePos = 0;
    this.peak = 0;
    this.meterEvery = Math.round(sampleRate / 30);
    this.sinceMeter = 0;
    this.meters = o.meters !== false;
    this.tap = new SkRecorderTap((m, move) => this.port.postMessage(m, move), sampleRate);   // recorder-worklet.js
    this.port.onmessage = (e) => this.onMessage(e.data);
  }

  onMessage(m) {
    const x = this.x;
    // Edits say which part they're for.
    if (m.p !== undefined && m.p !== this.part) this.part = x.sk_select_part(m.p);
    switch (m.t) {
      case "select": break;
      case "layout": this.w.withStrings([m.json], (p) => x.sk_set_multi_layout(p)); break;
      case "multi": this.w.withStrings([m.json], (p) => x.sk_multi_load(p)); this.part = x.sk_select_part(this.part); break;
      case "midi": this.queue.push(m.d); break;
      case "param": x.sk_set_param(m.i, m.v); break;
      case "name": this.w.withStrings([m.name], (p) => x.sk_set_name(p)); break;
      case "patch": this.w.withStrings([m.json], (p) => x.sk_load_patch(p)); break;
      case "custom": this.w.withStrings([m.id, m.json], (a, b) => x.sk_set_custom(a, b)); break;
      case "mod": this.w.withStrings([m.json], (p) => x.sk_set_mod(p)); break;
      case "shapes": this.w.withStrings([m.json], (p) => x.sk_set_shapes(p)); break;
      case "clock": {
        // Follow external MIDI clock: big differences are jumps, small ones
        // are absorbed gradually so the engine never sees a false jump.
        this.bpm = m.bpm;
        this.source = 1;
        if (m.playing && !this.playing) { this.beat = m.beat; this.clockCorr = 0; }
        this.playing = m.playing;
        const err = m.beat - this.beat;
        if (Math.abs(err) > 0.5) { this.beat = m.beat; this.clockCorr = 0; } else this.clockCorr = err;
        break;
      }
      case "transport":
        if (m.playing && !this.playing) this.beat = 0;  // start from the top
        this.bpm = m.bpm; this.playing = m.playing; this.num = m.num; this.den = m.den;
        this.source = m.source === "midi" ? 1 : 0;
        break;
      case "msg": {
        // For `to` (a part, or -1: every part in use), else the part it says (p).
        const v = m.v || [];
        x.sk_message_to(m.to !== undefined ? m.to : this.part, m.i, Math.min(4, v.length), v[0] || 0, v[1] || 0, v[2] || 0, v[3] || 0);
        break;
      }
      case "allOff": x.sk_all_notes_off(); this.tap.letGo(this.pos); break;
      case "panic": x.sk_panic(); this.tap.panic(this.pos); break;
      case "rec": this.tap.request(m.cmd); break;
      case "fxBypass": x.sk_set_fx_bypass(m.on ? 1 : 0); break;
      case "metronome": x.sk_set_metronome(m.on ? 1 : 0, m.sound | 0, +m.volume || 0, m.accent ? 1 : 0); break;
      // Recording automation (API.md §4b).
      case "autoArm": x.sk_auto_arm(m.layer | 0, +m.low || 0, +m.mid || 0, +m.high || 0, +m.modLow || 0, +m.step || 0); break;
      case "autoTouch": x.sk_auto_touch(+m.v || 0, m.on ? 1 : 0); break;
      case "autoWritten": x.sk_auto_written(); break;
      // Diagnostics (API.md §10a): between blocks, so the engine is idle.
      case "diag": this.port.postMessage({ t: "diag", id: m.id, json: this.w.str(x.sk_diagnostics()) }); break;
    }
  }

  process(inputs, outputs) {
    const out = outputs[0];
    const L = out[0], R = out[1] || out[0];
    const n = L.length;
    const x = this.x;
    const sched = this.schedule;
    const click = this.click && outputs[1] && outputs[1].length > 1 ? outputs[1] : null;
    this.tap.before(this.pos, { bpm: this.bpm, num: this.num, den: this.den, playing: this.playing, beat: this.beat });
    for (const d of this.queue) { this.tap.midi(this.pos, d); x.sk_midi(0, d[0], d[1] | 0, d[2] | 0); }
    this.queue.length = 0;
    // Offline renders may schedule messages ({sample, m: [index, values]})
    // and the FX bypass ({sample, b}); the block is split at each, as the
    // native render tool does, so the two agree sample for sample.
    const between = (e) => e.m !== undefined || e.b !== undefined;
    let done = 0;
    while (done < n) {
      const at = this.pos + done;
      while (this.si < sched.length && between(sched[this.si]) && sched[this.si].sample <= at) {
        const ev = sched[this.si++];
        if (ev.b !== undefined) { x.sk_set_fx_bypass(ev.b ? 1 : 0); continue; }
        const [i, v = []] = ev.m;
        x.sk_message(i, Math.min(4, v.length), v[0] || 0, v[1] || 0, v[2] || 0, v[3] || 0);
      }
      let end = n;
      for (let k = this.si; k < sched.length && sched[k].sample < this.pos + n; k++)
        if (between(sched[k])) { end = Math.min(end, sched[k].sample - this.pos); break; }
      if (end <= done) end = n;   // never stall
      while (this.si < sched.length && !between(sched[this.si]) && sched[this.si].sample < this.pos + end) {
        const ev = sched[this.si++];
        x.sk_midi(Math.max(0, ev.sample - at), ev.d[0], ev.d[1] | 0, ev.d[2] | 0);
      }
      const len = end - done;
      x.sk_process(len, this.bpm, this.playing ? 1 : 0, this.beat, this.num, this.den, this.source);
      // Views must be re-created if the module's memory grew.
      const buf = this.x.memory.buffer;
      L.set(new Float32Array(buf, x.sk_left(), len), done);
      if (R !== L) R.set(new Float32Array(buf, x.sk_right(), len), done);
      if (click) {
        click[0].set(new Float32Array(buf, x.sk_click_left(), len), done);
        click[1].set(new Float32Array(buf, x.sk_click_right(), len), done);
      }
      if (this.playing) {
        this.beat += (len / sampleRate) * (this.bpm / 60);
        if (this.clockCorr !== 0) {
          const step = this.clockCorr * Math.min(1, len / (sampleRate * 0.2));
          this.beat += step;
          this.clockCorr -= step;
          if (Math.abs(this.clockCorr) < 1e-6) this.clockCorr = 0;
        }
      }
      done = end;
    }
    this.tap.after(this.pos, L, R, n);
    this.pos += n;
    const l = L, r = R;

    // Parameters the engine moved (mapped MIDI controllers, ctx.setParam):
    // the page's copy follows (API.md §3).
    const nc = x.sk_take_param_changes();
    if (nc) {
      const ids = new Int32Array(this.x.memory.buffer, x.sk_param_change_buffer(), nc);
      const seen = new Set(), changes = [];
      // part << 20 | index (part 0 is the plain index)
      for (const id of ids) if (!seen.has(id)) { seen.add(id); changes.push([id & 0xfffff, x.sk_get_param_of(id >> 20, id & 0xfffff), id >> 20]); }
      this.port.postMessage({ t: "params", changes });
    }

    // Messages the synth posted for the page (API.md §9b).
    const nm = x.sk_take_messages();
    if (nm) {
      // Every part's, each as [index, values, part] (API.md §9b).
      const mb = new Float32Array(this.x.memory.buffer, x.sk_message_buffer(), nm * 7);
      const list = [];
      for (let k = 0; k < nm; k++) list.push([mb[k * 7 + 1], Array.from(mb.subarray(k * 7 + 3, k * 7 + 3 + mb[k * 7 + 2])), mb[k * 7]]);
      this.port.postMessage({ t: "msgs", list });
    }

    // What a hand did to the automation curve being recorded.
    const na = x.sk_auto_moves();
    if (na) {
      const mb = new Float32Array(this.x.memory.buffer, x.sk_auto_moves_buffer(), na * 6), list = [];
      for (let k = 0; k < na; k++) list.push(Array.from(mb.subarray(k * 6, k * 6 + 6)));
      this.port.postMessage({ t: "autoMoves", list });
    }

    if (!this.meters) return true;
    for (let i = 0; i < n; i++) {
      const v = 0.5 * (l[i] + r[i]);
      this.scope[this.scopePos] = v;
      this.scopePos = (this.scopePos + 1) % SCOPE;
      const a = Math.max(Math.abs(l[i]), Math.abs(r[i]));
      if (a > this.peak) this.peak = a;
    }
    this.sinceMeter += n;
    if (this.sinceMeter >= this.meterEvery) {
      this.sinceMeter = 0;
      const st = new Float32Array(this.x.memory.buffer, x.sk_stats(), 5);
      // Each voice's peak (a multi's parts), and the mix's before the limiter: the page's clip lights.
      const parts = x.sk_part_peaks ? new Float32Array(this.x.memory.buffer, x.sk_part_peaks(), 8).slice() : new Float32Array(8);
      const clip = st[2] > 0;
      const trace = new Float32Array(SCOPE);
      for (let i = 0; i < SCOPE; i++) trace[i] = this.scope[(this.scopePos + i) % SCOPE];
      // The keys down and the voices playing them: [key, bits, …] (API.md §5b).
      const keys = [];
      if (x.sk_key_parts) new Uint8Array(this.x.memory.buffer, x.sk_key_parts(), 128).forEach((bits, n) => { if (bits) keys.push(n, bits); });
      const mod = new Float32Array(this.meterCount);
      if (this.meterCount) mod.set(new Float32Array(this.x.memory.buffer, x.sk_mod_meters(), this.meterCount));
      this.port.postMessage({ t: "meter", voices: st[0], limiterDb: st[1], peak: this.peak, clip, parts, keys, beat: this.beat, playing: this.playing, bpm: this.bpm, sampleRate, scope: trace, mod }, [trace.buffer, mod.buffer, parts.buffer]);
      this.peak = 0;
    }
    return true;
  }
}

registerProcessor("synthkit", SynthkitProcessor);
