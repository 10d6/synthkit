// Audio output: creates the AudioContext and the worklet running the synth.

// A data: URL rather than a blob: URL, because Chrome refuses blob: worklets
// on pages opened straight from disk (file://).
function skWorkletUrl() {
  if (!skWorkletUrl.url) {
    const src = document.getElementById("sk-worklet").textContent;
    const bytes = skUtf8Encode(src);
    let bin = "";
    for (let i = 0; i < bytes.length; i += 0x8000) bin += String.fromCharCode.apply(null, bytes.slice(i, i + 0x8000));
    skWorkletUrl.url = "data:text/javascript;base64," + btoa(bin);
  }
  return skWorkletUrl.url;
}

class Audio {
  constructor(wasmBytes, pack) {
    this.wasm = wasmBytes;
    this.pack = pack;         // the sample pack's loader (pack.js), or null
    this.ctx = null;
    this.node = null;
    this.onMeter = null;
    this.onLog = null;
    this.onMessages = null;   // ([[index, values], …]) from the synth
    this.onParams = null;     // ([[index, value], …]) parameters the engine moved
    this.onAutoMoves = null;  // ([[part, kind, layer, pattern, step, value], …]) automation being recorded
    this.onRecord = null;     // (message) from a take being recorded (recorder.js)
    this.onSend = null;       // (message) about to go to the synth (recorder.js)
    this.starting = null;
  }

  get running() { return !!this.node && this.ctx.state === "running"; }

  // Browsers only let audio start during a click or key press. Called outside
  // one (a message or MIDI before the first click), the context starts
  // suspended; the next call, from a click, resumes it, and the first
  // attempt then completes.
  start(model, transport) {
    if (this.starting) {
      if (this.ctx && this.ctx.state !== "running") this.ctx.resume().catch(() => {});
      return this.starting;
    }
    const attempt = (async () => {
      this.ctx = new AudioContext({ latencyHint: "interactive" });
      await this.ctx.audioWorklet.addModule(skWorkletUrl());
      const pack = this.pack ? await this.pack.load() : null;
      this.node = new AudioWorkletNode(this.ctx, "synthkit", {
        numberOfInputs: 0,
        numberOfOutputs: 2,   // the sound, and the metronome (so Record can leave it out)
        outputChannelCount: [2, 2],
        processorOptions: {
          separateClick: true,
          wasm: this.wasm.slice().buffer,
          pack: pack ? pack.buffer : undefined,
          // A multi carries every part's patch; otherwise the one patch.
          patch: model.multi ? undefined : JSON.stringify(model.savePatch()),
          custom: model.multi ? undefined : model.customSnapshot(),
          multi: model.multi ? JSON.stringify(model.multiSave()) : undefined,
          part: model.part,
          transport,
        },
      });
      this.node.port.onmessage = (e) => {
        const m = e.data;
        if (m.t === "meter" && this.onMeter) this.onMeter(m);
        else if (m.t === "msgs" && this.onMessages) this.onMessages(m.list);
        else if (m.t === "params" && this.onParams) this.onParams(m.changes);
        else if (m.t === "autoMoves") { if (this.onAutoMoves) this.onAutoMoves(m.list); }
        else if (m.t === "rec") { if (this.onRecord) this.onRecord(m); }
        else if (m.t === "diag") this.diagReply(m);
        else if (m.t === "log") { console.error("[synth]", m.msg); if (this.onLog) this.onLog(m.msg); }
      };
      this.node.onprocessorerror = () => { if (this.onLog) this.onLog("The synth stopped with an error. Reload the page to restart it."); };
      this.node.connect(this.ctx.destination, 0);
      this.node.connect(this.ctx.destination, 1);
      if (this.ctx.state !== "running") await this.ctx.resume();
    })();
    this.starting = attempt.catch((err) => {
      // Let the next click try again from scratch.
      this.starting = null;
      if (this.ctx) this.ctx.close().catch(() => {});
      this.ctx = null;
      this.node = null;
      throw err;
    });
    return this.starting;
  }

  send(msg) {
    if (!this.node) return;
    if (this.onSend) this.onSend(msg);
    this.node.port.postMessage(msg);
  }
  midi(bytes) { this.send({ t: "midi", d: bytes }); }

  // Diagnostics (API.md §10a): the engine's recent events and counts, or
  // null if the sound hasn't started (or doesn't answer within a second).
  diagnostics() {
    if (!this.node) return Promise.resolve(null);
    this.diagWait = this.diagWait || new Map();
    const id = (this.diagId = (this.diagId || 0) + 1);
    return new Promise((resolve) => {
      this.diagWait.set(id, resolve);
      this.send({ t: "diag", id });
      setTimeout(() => { if (this.diagWait.delete(id)) resolve(null); }, 1000);
    });
  }
  diagReply(m) {
    const resolve = this.diagWait && this.diagWait.get(m.id);
    if (!resolve) return;
    this.diagWait.delete(m.id);
    try { resolve(JSON.parse(m.json)); } catch (e) { resolve(null); }
  }

  // Sink interface used by Model.
  // part(): which part an edit is for (a multi's selected part).
  sink(part = () => 0) {
    return {
      param: (i, v) => this.send({ t: "param", i, v, p: part() }),
      patch: (json) => this.send({ t: "patch", json, p: part() }),
      custom: (id, json) => this.send({ t: "custom", id, json, p: part() }),
      mod: (json) => this.send({ t: "mod", json, p: part() }),
      shapes: (json) => this.send({ t: "shapes", json, p: part() }),
      message: (i, v) => this.send({ t: "msg", i, v, p: part() }),
      select: (p) => this.send({ t: "select", p }),
      // The same for a part that isn't selected (the rack's voice strips).
      paramAt: (p, i, v) => this.send({ t: "param", i, v, p }),
      name: (p, name) => this.send({ t: "name", name, p }),
      layout: (json) => this.send({ t: "layout", json }),
      multi: (json) => this.send({ t: "multi", json }),
    };
  }

  // Render offline through the same worklet (used by tests, and handy for
  // bouncing a phrase). events: [{t: seconds, d: [status, d1, d2]}].
  static async renderOffline(wasmBytes, { pack, patch, custom, multi, events = [], seconds = 2, sampleRate = 48000, transport, metronome }) {
    const len = Math.ceil(seconds * sampleRate);
    const ctx = new OfflineAudioContext(2, len, sampleRate);
    await ctx.audioWorklet.addModule(skWorkletUrl());
    // events: {t, d: [MIDI bytes]}, {t, m: [message index, values]} or
    // {t, b: true/false} (the FX bypass, API.md §8); at the same time,
    // messages and the bypass go first (as in the native render tool).
    const between = (e) => e.m !== undefined || e.b !== undefined;
    const schedule = events.map((e) => {
      const sample = Math.round(e.t * sampleRate);
      return e.m ? { sample, m: e.m } : e.b !== undefined ? { sample, b: !!e.b } : { sample, d: e.d };
    }).sort((a, b) => a.sample - b.sample || (between(b) ? 1 : 0) - (between(a) ? 1 : 0));
    const node = new AudioWorkletNode(ctx, "synthkit", {
      numberOfInputs: 0,
      numberOfOutputs: 1,
      outputChannelCount: [2],
      processorOptions: { wasm: wasmBytes.slice().buffer, pack: pack ? pack.buffer : undefined, patch, custom, multi, schedule, transport, metronome, meters: false },
    });
    node.connect(ctx.destination);
    const buf = await ctx.startRendering();
    return { left: buf.getChannelData(0), right: buf.getChannelData(1), sampleRate };
  }
}
