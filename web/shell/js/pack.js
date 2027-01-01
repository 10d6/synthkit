// The synth's sample pack (API.md §5c): files beside the page, each a script
// that hands over a part of it in base64 (pack.py). Loading starts as the page
// opens, so it's usually done by the first click. Only the copy of the synth
// that makes the sound gets it; in the plugin, the plugin has its own.

const skPackWaiting = new Map();   // "id/part" -> fn(base64)
if (typeof window !== "undefined") window.skPackPart = (id, i, b64) => { const fn = skPackWaiting.get(id + "/" + i); if (fn) fn(b64); };

class SamplePack {
  // info: { id, bytes, parts: [file name], dirs: [folder, tried in order] }
  constructor(info) {
    this.info = info;
    this.bytes = null;
    this.progress = 0;        // 0…1
    this.onProgress = null;   // (0…1)
    this.loading = null;
  }

  // The whole pack, as a Uint8Array. A failed load can be tried again.
  load() {
    if (!this.loading) this.loading = this.fetchAll().catch((err) => { this.loading = null; throw err; });
    return this.loading;
  }

  async fetchAll() {
    const { id, bytes, parts } = this.info;
    const out = new Uint8Array(bytes);
    let at = 0;
    for (let i = 0; i < parts.length; i++) {
      const part = skBase64ToBytes(await this.part(id, i));
      if (at + part.length > bytes) throw new Error("the samples don't match this page");
      out.set(part, at);
      at += part.length;
      this.progress = at / bytes;
      if (this.onProgress) this.onProgress(this.progress);
    }
    if (at !== bytes) throw new Error("the samples don't match this page");
    return (this.bytes = out);
  }

  async part(id, i) {
    for (const dir of this.info.dirs) {
      const text = await this.script(dir + this.info.parts[i], id + "/" + i);
      if (text !== null) { this.info.dirs = [dir]; return text; }   // the rest are there too
    }
    throw new Error("the samples didn't load. They're in the folder beside this page: keep the two together, and check your connection");
  }

  // Runs one part's script: its base64, or null if it isn't there.
  script(src, key) {
    return new Promise((resolve) => {
      let text = null;
      skPackWaiting.set(key, (b64) => { text = b64; });
      const el = document.createElement("script");
      el.onload = el.onerror = () => { skPackWaiting.delete(key); el.remove(); resolve(text); };
      el.src = src;
      document.head.append(el);
    });
  }
}
