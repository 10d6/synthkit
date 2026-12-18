// The metronome (API.md §7): clicks on the beat while the tempo clock plays,
// made by the engine so they land exactly on the beat. Beside Play: a toggle,
// and ▾ for its sound, volume and accent. A page setting (kept like the theme,
// in this browser or the plugin's settings file), never part of a sound.
// Turning it on in the browser starts the clock, since it only clicks while
// that plays; in the plugin the DAW's transport rules, and it clicks while the
// window is open.

const SK_METRO_KEY = "synthkit:metronome";

class Metronome {
  constructor(app) {
    this.app = app;
    this.sounds = (app.model.info.synth.metronomeSounds || ["Click", "Woodblock", "Beep", "Hi-hat"]).slice();
    const saved = skStore.get(SK_METRO_KEY, {}) || {};
    this.s = {
      on: !!saved.on,
      sound: Math.min(this.sounds.length - 1, Math.max(0, saved.sound | 0)),
      volume: Number.isFinite(saved.volume) ? Math.min(0, Math.max(-40, saved.volume)) : -6,
      accent: saved.accent !== false,
    };
    this.pop = null;
    this.build();
  }

  build() {
    const note = svg("svg", { viewBox: "0 0 16 16", width: 14, height: 14, "aria-hidden": "true" });
    note.append(svg("path", { d: "M5 14 L7.5 2 h1 L11 14 Z", fill: "none", stroke: "currentColor", "stroke-width": 1.4, "stroke-linejoin": "round" }),
      svg("path", { d: "M8 9 L12.5 4", stroke: "currentColor", "stroke-width": 1.4, "stroke-linecap": "round" }));
    this.toggle = h("button", { type: "button", class: "btn metro-btn", "aria-pressed": "false",
      onclick: () => this.setOn(!this.s.on) }, note, h("span", { text: "Click" }));
    this.more = h("button", { type: "button", class: "btn btn-quiet btn-icon metro-more", title: "Metronome sound and volume",
      "aria-label": "Metronome sound and volume", "aria-haspopup": "dialog", "aria-expanded": "false",
      onclick: (e) => { e.stopPropagation(); this.pop ? this.close() : this.open(); } }, "▾");
    this.el = h("span", { class: "metro" }, this.toggle, this.more);
    this.show();
  }

  // Into the engine; at audio start too (app.startAudio).
  send() {
    this.app.audio.send({ t: "metronome", on: this.s.on, sound: this.s.sound, volume: this.s.volume, accent: this.s.accent });
  }

  save() { skStore.set(SK_METRO_KEY, this.s); }

  set(change) {
    Object.assign(this.s, change);
    this.save();
    this.send();
    this.show();
  }

  setOn(on) {
    this.set({ on: !!on });
    // It only clicks while the clock plays: on, in the browser, starts it.
    if (on && !this.app.host && this.app.transport && !this.app.transport.playing && this.app.togglePlay) this.app.togglePlay();
  }

  show() {
    this.toggle.setAttribute("aria-pressed", String(this.s.on));
    this.toggle.classList.toggle("is-on", this.s.on);
    const what = `${this.sounds[this.s.sound]}, ${this.s.volume} dB${this.s.accent ? ", first beat accented" : ""}`;
    this.toggle.title = this.s.on
      ? `Metronome on (${what}): clicks on the beat while the tempo clock plays. Click to turn it off.`
      : `Metronome: clicks on the beat while the tempo clock plays (${what}).`;
  }

  open() {
    this.pop = h("div", { class: "menu metro-pop", role: "dialog", "aria-label": "Metronome" });
    this.fill();
    document.body.append(this.pop);
    const r = this.more.getBoundingClientRect();
    const w = this.pop.offsetWidth, hh = this.pop.offsetHeight;
    // Above the button when the tempo bar is at the bottom of the window.
    const top = r.top - hh - 6 > 8 && r.bottom + hh + 6 > window.innerHeight ? r.top - hh - 6 : r.bottom + 6;
    this.pop.style.left = `${Math.max(8, Math.min(window.innerWidth - w - 8, r.left))}px`;
    this.pop.style.top = `${Math.max(8, top)}px`;
    this.more.setAttribute("aria-expanded", "true");
    this.onDoc = (e) => { if (this.pop && !this.pop.contains(e.target) && e.target !== this.more) this.close(); };
    this.onKey = (e) => { if (e.key === "Escape") { this.close(); this.more.focus(); } };
    setTimeout(() => { document.addEventListener("pointerdown", this.onDoc); document.addEventListener("keydown", this.onKey); });
    const first = this.pop.querySelector("select");
    if (first) first.focus();
  }

  close() {
    if (!this.pop) return;
    this.pop.remove();
    this.pop = null;
    this.more.setAttribute("aria-expanded", "false");
    document.removeEventListener("pointerdown", this.onDoc);
    document.removeEventListener("keydown", this.onKey);
  }

  fill() {
    const sound = h("select", { class: "metro-sound", "aria-label": "Metronome sound", onchange: () => this.set({ sound: Number(sound.value) }) },
      ...this.sounds.map((n, i) => h("option", { value: i, text: n })));
    sound.value = String(this.s.sound);
    const vol = h("input", { type: "range", class: "metro-volume", min: -40, max: 0, step: 1, value: this.s.volume, "aria-label": "Metronome volume in dB" });
    const volText = h("span", { class: "metro-db", text: `${this.s.volume} dB` });
    vol.addEventListener("input", () => { volText.textContent = `${vol.value} dB`; this.set({ volume: Number(vol.value) }); });
    const accent = h("input", { type: "checkbox", class: "metro-accent" });
    accent.checked = this.s.accent;
    accent.addEventListener("change", () => this.set({ accent: accent.checked }));
    for (const el of [sound, vol, accent]) el.addEventListener("keydown", (e) => { if (e.key !== "Escape") e.stopPropagation(); });
    this.pop.replaceChildren(
      h("div", { class: "metro-row" }, h("span", { class: "metro-label", text: "Sound" }), sound),
      h("div", { class: "metro-row" }, h("span", { class: "metro-label", text: "Volume" }), vol, volText),
      h("label", { class: "metro-row sk-check" }, accent, h("span", { text: "Accent the first beat of the bar" })),
      h("div", { class: "metro-hint", text: this.app.host ? "Clicks while your DAW plays and this window is open." : "Clicks while the tempo clock plays (Play, or Space)." }));
  }
}
