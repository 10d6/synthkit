// Recording, on the audio thread (PAGE.md §9, "Recording"). The synth's
// processor hands this every MIDI message it applies and every block it
// renders; while a take runs it passes both to the page (js/recorder.js),
// stamped with the same frame count, so the WAV and the MIDI file line up to
// the sample. Between takes it only keeps track of what's held (keys, pedals,
// wheels), so a take that starts mid-phrase knows what was already down.
//
// To the page, as { t: "rec", k, … }:
//   start  frame, transport, held: [bytes…]
//   chunk  frame, audio (interleaved stereo), events: [[frame, bytes]…],
//          tempo: [{ frame, bpm, num, den, playing, beat }…]
//   stop   frame: the notes end here; the tail is still being recorded
//   end    frame: nothing more comes
const REC_CHUNK = 4096;         // frames per message
const REC_QUIET = 0.0003;       // about -70 dB: the tail has faded…
const REC_QUIET_SECONDS = 0.5;  // …once it has been this quiet for this long
const REC_TAIL_SECONDS = 10;    // the longest tail

class SkRecorderTap {
  constructor(post, sampleRate) {
    this.post = post;
    this.sr = sampleRate;
    this.state = "idle";       // idle, recording, tail
    this.held = new Map();     // channel << 7 | note -> velocity
    this.cc = new Map();       // channel << 7 | controller -> value
    this.bend = new Map();     // channel -> [lsb, msb]
    this.touch = new Map();    // channel -> channel pressure
    this.wants = [];           // requests from the page, applied at the next block
  }

  // From the page: "start", "stop" (keep the tail) or "end" (now).
  request(cmd) { this.wants.push(cmd); }

  // A MIDI message the engine gets at `frame`.
  midi(frame, d) {
    const st = d[0] & 0xf0, ch = d[0] & 15, key = (ch << 7) | (d[1] & 127);
    if (st === 0x90 && d[2] > 0) {
      if (this.state === "tail") this.end(frame);   // a new phrase isn't this take's tail
      this.held.set(key, d[2]);
    } else if (st === 0x80 || st === 0x90) this.held.delete(key);
    else if (st === 0xb0) {
      if (d[1] === 120 || d[1] === 123) this.letGo(frame, ch);
      else if (d[1] === 121) {   // reset all controllers
        for (const k of [...this.cc.keys()]) if (k >> 7 === ch) this.cc.delete(k);
        this.bend.delete(ch);
        this.touch.delete(ch);
      }
      else if (d[1] < 120) this.cc.set(key, d[2]);
    } else if (st === 0xe0) this.bend.set(ch, [d[1], d[2]]);
    else if (st === 0xd0) this.touch.set(ch, d[1]);
    this.event(frame, [d[0], d[1] | 0, d[2] | 0]);
  }
  event(frame, bytes) { if (this.state === "recording") this.events.push([frame, bytes]); }

  // All notes off on a channel (undefined: every one): as note-offs, since a
  // DAW may not act on the controller in a MIDI file.
  letGo(frame, channel) {
    for (const key of [...this.held.keys()]) {
      if (channel !== undefined && key >> 7 !== channel) continue;
      this.held.delete(key);
      this.event(frame, [0x80 | (key >> 7), key & 127, 64]);
    }
  }
  // Stop all sound: the pedals come up too.
  panic(frame) {
    this.letGo(frame);
    this.pedalsUp(frame);
  }
  pedalsUp(frame) {
    for (const [key, v] of this.cc) {
      const n = key & 127;
      if (n < 64 || n > 69 || n === 65 || n === 68 || !v) continue;   // sustain, sostenuto, soft, hold 2
      this.cc.set(key, 0);
      this.event(frame, [0xb0 | (key >> 7), n, 0]);
    }
  }

  // What's held now, as messages: controllers first, so a held note finds its pedal down.
  snapshot() {
    const out = [];
    for (const [key, v] of this.cc) out.push([0xb0 | (key >> 7), key & 127, v]);
    for (const [ch, [a, b]] of this.bend) out.push([0xe0 | ch, a, b]);
    for (const [ch, v] of this.touch) out.push([0xd0 | ch, v, 0]);
    for (const [key, v] of this.held) out.push([0x90 | (key >> 7), key & 127, v]);
    return out;
  }

  // Before a block: `tr` is the transport it will play with. (Any MIDI for
  // the block comes after this, so a take holds every note from its start.)
  before(frame, tr) {
    while (this.wants.length) this.act(this.wants.shift(), frame, tr);
    if (this.state !== "recording") return;
    const o = this.tr;
    if (o.bpm !== tr.bpm || o.num !== tr.num || o.den !== tr.den || o.playing !== tr.playing) {
      this.tr = { ...tr };
      this.tempo.push({ frame, ...tr });
    }
  }
  act(want, frame, tr) {
    if (want === "start" && this.state === "idle") {
      this.state = "recording";
      this.audio = new Float32Array(REC_CHUNK * 2);
      this.fill = 0;
      this.chunkFrame = frame;
      this.events = [];
      this.tempo = [];
      this.tr = { ...tr };
      this.post({ t: "rec", k: "start", frame, transport: { ...tr }, held: this.snapshot() });
    } else if (want === "stop" && this.state === "recording") {
      this.flush();
      this.state = "tail";
      this.quiet = 0;
      this.tailEnd = frame + Math.round(REC_TAIL_SECONDS * this.sr);
      this.post({ t: "rec", k: "stop", frame });
    } else if (want === "end" && this.state !== "idle") this.end(frame);
  }

  // After a block: what it rendered, without the metronome.
  after(frame, L, R, n) {
    if (this.state === "idle") return;
    let peak = 0;
    for (let i = 0; i < n; i++) {
      const l = L[i], r = R[i];
      this.audio[this.fill * 2] = l;
      this.audio[this.fill * 2 + 1] = r;
      const a = Math.max(Math.abs(l), Math.abs(r));
      if (a > peak) peak = a;
      if (++this.fill === REC_CHUNK) { this.flush(); this.chunkFrame = frame + i + 1; }
    }
    if (this.state !== "tail") return;
    this.quiet = peak < REC_QUIET ? this.quiet + n : 0;
    if (this.quiet >= REC_QUIET_SECONDS * this.sr || frame + n >= this.tailEnd) this.end(frame + n);
  }

  flush() {
    if (!this.fill && !this.events.length && !this.tempo.length) return;
    const audio = this.fill === REC_CHUNK ? this.audio : this.audio.slice(0, this.fill * 2);
    this.post({ t: "rec", k: "chunk", frame: this.chunkFrame, audio, events: this.events, tempo: this.tempo }, [audio.buffer]);
    this.audio = new Float32Array(REC_CHUNK * 2);
    this.chunkFrame += this.fill;
    this.fill = 0;
    this.events = [];
    this.tempo = [];
  }
  end(frame) {
    this.flush();
    this.state = "idle";
    this.audio = null;
    this.post({ t: "rec", k: "end", frame });
  }
}
