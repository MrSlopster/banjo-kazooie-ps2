(() => {
  "use strict";

  const EXPECTED_SHA1 = "1fe1632098865f639e22c11b9a81ee8f29c75d7a";
  const ROM_TRIM_SIZE = 0xF19250;
  const STUB_MAGIC = "BKPS2ROM_STUBv01";
  const GAME_ID = "BANJ_000.01";
  const STUB_URLS = {
    "30-spu2": "./banjo-stub.elf.gz",
    "60-spu2": "./banjo-stub-60fps.elf.gz",
    "30-sw":   "./banjo-stub-swaudio.elf.gz",
    "60-sw":   "./banjo-stub-60fps-swaudio.elf.gz",
  };

  const el = {
    buildMeta: document.getElementById("build-meta"),
    dropzone: document.getElementById("dropzone"),
    dropTitle: document.getElementById("dropzone-title"),
    dropSub: document.getElementById("dropzone-sub"),
    romInput: document.getElementById("rom-input"),
    romStatus: document.getElementById("rom-status"),
    stFile: document.getElementById("st-file"),
    stFmt: document.getElementById("st-fmt"),
    stSha1: document.getElementById("st-sha1"),
    stVerify: document.getElementById("st-verify"),
    allowUnverified: document.getElementById("allow-unverified"),
    optSpu2: document.getElementById("opt-spu2"),
    opt60fps: document.getElementById("opt-60fps"),
    btnElf: document.getElementById("btn-elf"),
    btnIso: document.getElementById("btn-iso"),
    progressWrap: document.getElementById("progress-wrap"),
    progressFill: document.getElementById("progress-fill"),
    progressText: document.getElementById("progress-text"),
    logDetails: document.getElementById("log-details"),
    logOutput: document.getElementById("log-output"),
  };

  let currentRomZ64 = null;
  let currentSha1Ok = false;
  const cachedStubElfs = {};
  let busy = false;
  let selectionGen = 0;

  function log(msg) {
    const ts = new Date().toLocaleTimeString();
    if (el.logOutput.textContent === "Waiting for ROM file…") {
      el.logOutput.textContent = "";
    }
    el.logOutput.textContent += `[${ts}] ${msg}\n`;
    el.logOutput.scrollTop = el.logOutput.scrollHeight;
  }

  function setProgress(pct, text) {
    el.progressWrap.classList.remove("hidden");
    el.progressFill.style.width = `${Math.max(0, Math.min(100, pct))}%`;
    el.progressText.textContent = text;
  }

  function updateButtons() {
    const ready = !busy && currentRomZ64 !== null && (currentSha1Ok || el.allowUnverified.checked);
    el.btnElf.disabled = !ready;
    el.btnIso.disabled = !ready;
  }

  async function loadBuildInfo() {
    try {
      const res = await fetch("./build-info.json", { cache: "no-store" });
      if (!res.ok) throw new Error(`HTTP ${res.status}`);
      const info = await res.json();
      const kb = info.stub_gz_bytes ? ` · ${(info.stub_gz_bytes / 1024).toFixed(0)} KiB stub` : "";
      const ver = info.version ? `Release ${info.version}` : `Build ${info.short_commit || "dev"}`;
      el.buildMeta.textContent = `${ver} (${info.date || "local"})${kb}`;
    } catch {
      el.buildMeta.textContent = "Local / Unreleased Preview";
    }
  }

  function normalizeRom(buf) {
    const raw = new Uint8Array(buf);
    if (raw.length < 4) throw new Error("File is too small to be an N64 ROM.");
    const m0 = raw[0], m1 = raw[1], m2 = raw[2], m3 = raw[3];

    if (m0 === 0x80 && m1 === 0x37 && m2 === 0x12 && m3 === 0x40) {
      return { bytes: raw, format: "z64 (big-endian)" };
    }
    if (m0 === 0x37 && m1 === 0x80 && m2 === 0x40 && m3 === 0x12) {
      if (raw.length % 2 !== 0) throw new Error("Invalid .v64 ROM (odd length).");
      const out = new Uint8Array(raw.length);
      for (let i = 0; i < raw.length; i += 2) {
        out[i] = raw[i + 1];
        out[i + 1] = raw[i];
      }
      return { bytes: out, format: "v64 (byte-swapped → z64)" };
    }
    if (m0 === 0x40 && m1 === 0x12 && m2 === 0x37 && m3 === 0x80) {
      if (raw.length % 4 !== 0) throw new Error("Invalid .n64 ROM (length not multiple of 4).");
      const out = new Uint8Array(raw.length);
      for (let i = 0; i < raw.length; i += 4) {
        out[i] = raw[i + 3];
        out[i + 1] = raw[i + 2];
        out[i + 2] = raw[i + 1];
        out[i + 3] = raw[i];
      }
      return { bytes: out, format: "n64 (little-endian → z64)" };
    }
    const hex = [m0, m1, m2, m3].map((b) => b.toString(16).padStart(2, "0")).join("").toUpperCase();
    throw new Error(`Unrecognized N64 ROM header magic 0x${hex}.`);
  }

  async function sha1Hex(bytes) {
    const digest = await crypto.subtle.digest("SHA-1", bytes);
    return Array.from(new Uint8Array(digest))
      .map((b) => b.toString(16).padStart(2, "0"))
      .join("");
  }

  async function handleRomFile(file) {
    if (!file) return;
    const gen = ++selectionGen;
    busy = true;
    currentRomZ64 = null;
    currentSha1Ok = false;
    updateButtons();

    try {
      setProgress(15, `Reading ${file.name}…`);
      log(`Selected file: ${file.name} (${file.size.toLocaleString()} bytes)`);
      const buf = await file.arrayBuffer();
      if (gen !== selectionGen) return;

      setProgress(40, "Detecting N64 ROM byte order…");
      const { bytes, format } = normalizeRom(buf);
      if (bytes.length < ROM_TRIM_SIZE) {
        throw new Error(`ROM is too small (${bytes.length} bytes; need at least ${ROM_TRIM_SIZE} bytes).`);
      }

      setProgress(70, "Computing SHA-1 checksum…");
      const sha1 = await sha1Hex(bytes);
      if (gen !== selectionGen) return;
      const ok = sha1 === EXPECTED_SHA1;

      currentRomZ64 = bytes;
      currentSha1Ok = ok;

      el.romStatus.classList.remove("hidden");
      el.stFile.textContent = `${file.name} (${(bytes.length / 1048576).toFixed(2)} MiB)`;
      el.stFmt.textContent = format;
      el.stSha1.textContent = sha1;
      el.stVerify.className = "value " + (ok ? "ok" : "warn");
      el.stVerify.textContent = ok
        ? "Matched Banjo-Kazooie (USA v1.0)"
        : "Mismatch (check option below to override)";
      el.dropTitle.textContent = `Loaded: ${file.name}`;

      log(`Format: ${format}`);
      log(`SHA-1: ${sha1} (${ok ? "VERIFIED US v1.0" : "MISMATCH"})`);
      setProgress(100, ok ? "ROM verified and ready to build!" : "ROM loaded (SHA-1 mismatch).");
    } catch (err) {
      if (gen !== selectionGen) return;
      el.romStatus.classList.remove("hidden");
      el.stFile.textContent = file.name;
      el.stFmt.textContent = "Invalid";
      el.stSha1.textContent = "—";
      el.stVerify.className = "value err";
      el.stVerify.textContent = err.message;
      log(`ERROR: ${err.message}`);
      el.logDetails.open = true;
      setProgress(0, `Error: ${err.message}`);
    } finally {
      if (gen === selectionGen) {
        busy = false;
        updateButtons();
      }
    }
  }

  async function fetchStubElf(use60fps, useSpu2) {
    const key = `${use60fps ? "60" : "30"}-${useSpu2 ? "spu2" : "sw"}`;
    const label = `${use60fps ? "60" : "30"} FPS, ${useSpu2 ? "SPU2 HW" : "SW"} audio`;
    if (cachedStubElfs[key]) return cachedStubElfs[key];
    const url = STUB_URLS[key];
    log(`Fetching ${url}…`);
    const res = await fetch(url);
    if (!res.ok) {
      throw new Error(`Failed to fetch ${url} (HTTP ${res.status}).`);
    }
    const gzBytes = new Uint8Array(await res.arrayBuffer());
    log(`Downloaded compressed stub (${label}): ${(gzBytes.length / 1024).toFixed(1)} KiB`);

    if (typeof DecompressionStream === "undefined") {
      throw new Error("Your browser does not support DecompressionStream('gzip'). Please use a modern browser or the Python CLI injector.");
    }
    const ds = new DecompressionStream("gzip");
    const stream = new Blob([gzBytes]).stream().pipeThrough(ds);
    const elfBytes = new Uint8Array(await new Response(stream).arrayBuffer());
    log(`Decompressed stub ELF (${label}): ${(elfBytes.length / 1048576).toFixed(2)} MiB`);
    cachedStubElfs[key] = elfBytes;
    return elfBytes;
  }

  function findBkromSection(elf) {
    if (elf.length < 52 || elf[0] !== 0x7F || elf[1] !== 0x45 || elf[2] !== 0x4C || elf[3] !== 0x46) {
      throw new Error("Stub is not a valid ELF file.");
    }
    const dv = new DataView(elf.buffer, elf.byteOffset, elf.byteLength);
    const eShoff = dv.getUint32(32, true);
    const eShentsize = dv.getUint16(46, true);
    const eShnum = dv.getUint16(48, true);
    const eShstrndx = dv.getUint16(50, true);

    if (!eShoff || !eShnum || eShstrndx >= eShnum) {
      throw new Error("Stub ELF is missing its section header table.");
    }

    const strShOff = eShoff + eShstrndx * eShentsize;
    const shstrOffset = dv.getUint32(strShOff + 16, true);
    const shstrSize = dv.getUint32(strShOff + 20, true);
    const dec = new TextDecoder("ascii");

    for (let i = 0; i < eShnum; i++) {
      const ent = eShoff + i * eShentsize;
      const shName = dv.getUint32(ent + 0, true);
      const shOffset = dv.getUint32(ent + 16, true);
      const shSize = dv.getUint32(ent + 20, true);

      let end = shstrOffset + shName;
      const limit = shstrOffset + shstrSize;
      while (end < limit && elf[end] !== 0) end++;
      const name = dec.decode(elf.subarray(shstrOffset + shName, end));
      if (name === ".bkrom") {
        return { offset: shOffset, size: shSize };
      }
    }
    throw new Error("Could not find .bkrom section in stub ELF.");
  }

  function buildInjectedElf(stubElf, romZ64) {
    const { offset, size } = findBkromSection(stubElf);
    if (size !== ROM_TRIM_SIZE) {
      throw new Error(`Unexpected .bkrom size 0x${size.toString(16)} (expected 0x${ROM_TRIM_SIZE.toString(16)}).`);
    }
    const magic = new TextDecoder("ascii").decode(stubElf.subarray(offset, offset + STUB_MAGIC.length));
    if (magic !== STUB_MAGIC) {
      throw new Error(`Stub .bkrom sentinel mismatch (${magic}).`);
    }
    const out = new Uint8Array(stubElf.length);
    out.set(stubElf);
    out.set(romZ64.subarray(0, ROM_TRIM_SIZE), offset);
    log(`Injected 0x${ROM_TRIM_SIZE.toString(16)} ROM bytes into .bkrom @ file offset 0x${offset.toString(16)}`);
    return out;
  }

  function buildPs2Iso(elfBytes) {
    const SECTOR = 2048;
    const enc = new TextEncoder();

    const padLen = (n) => Math.ceil(n / SECTOR) * SECTOR;

    function writeBoth16(arr, off, v) {
      const dv = new DataView(arr.buffer, arr.byteOffset, arr.byteLength);
      dv.setUint16(off, v, true);
      dv.setUint16(off + 2, v, false);
    }

    function writeBoth32(arr, off, v) {
      const dv = new DataView(arr.buffer, arr.byteOffset, arr.byteLength);
      dv.setUint32(off, v, true);
      dv.setUint32(off + 4, v, false);
    }

    function makeDirRecord(nameBytes, lba, size, isDir) {
      const recLen = 33 + nameBytes.length + ((33 + nameBytes.length) % 2);
      const rec = new Uint8Array(recLen);
      rec[0] = recLen;
      rec[1] = 0;
      writeBoth32(rec, 2, lba);
      writeBoth32(rec, 10, size);
      rec.set([126, 1, 1, 0, 0, 0, 0], 18); // 2026-01-01
      rec[25] = isDir ? 0x02 : 0x00;
      rec[26] = 0;
      rec[27] = 0;
      writeBoth16(rec, 28, 1);
      rec[32] = nameBytes.length;
      rec.set(nameBytes, 33);
      return rec;
    }

    const systemCnf = enc.encode(`BOOT2 = cdrom0:\\${GAME_ID};1\r\nVER = 1.00\r\nVMODE = NTSC\r\n`);
    const rootLba = 20;
    const cnfLba = 21;
    const elfLba = 22;
    const elfSectors = Math.ceil(elfBytes.length / SECTOR);
    const totalSectors = elfLba + elfSectors + 16;

    const iso = new Uint8Array(totalSectors * SECTOR);

    // LBA 16: Primary Volume Descriptor
    const pvd = iso.subarray(16 * SECTOR, 17 * SECTOR);
    pvd[0] = 1;
    pvd.set(enc.encode("CD001"), 1);
    pvd[6] = 1;
    pvd.fill(0x20, 8, 72);
    pvd.set(enc.encode("PLAYSTATION"), 8);
    pvd.set(enc.encode("BANJO_KAZOOIE_PS2"), 40);
    writeBoth32(pvd, 80, totalSectors);
    writeBoth16(pvd, 120, 1);
    writeBoth16(pvd, 124, 1);
    writeBoth16(pvd, 128, SECTOR);
    writeBoth32(pvd, 132, 10);
    const pvdDv = new DataView(pvd.buffer, pvd.byteOffset, pvd.byteLength);
    pvdDv.setUint32(140, 18, true);
    pvdDv.setUint32(148, 19, false);
    const rootRec = makeDirRecord(new Uint8Array([0]), rootLba, SECTOR, true);
    pvd.set(rootRec, 156);
    pvd.fill(0x20, 190, 813);
    pvd.set(enc.encode("2026010100000000"), 813);
    pvd.set(enc.encode("2026010100000000"), 830);
    pvd.set(enc.encode("0000000000000000"), 847);
    pvd.set(enc.encode("0000000000000000"), 864);
    pvd[881] = 1;

    // LBA 17: Volume Descriptor Set Terminator
    const vdst = iso.subarray(17 * SECTOR, 18 * SECTOR);
    vdst[0] = 255;
    vdst.set(enc.encode("CD001"), 1);
    vdst[6] = 1;

    // LBA 18: L-Path Table
    const lPath = iso.subarray(18 * SECTOR, 19 * SECTOR);
    lPath[0] = 1;
    const lDv = new DataView(lPath.buffer, lPath.byteOffset, lPath.byteLength);
    lDv.setUint32(2, rootLba, true);
    lDv.setUint16(6, 1, true);

    // LBA 19: M-Path Table
    const mPath = iso.subarray(19 * SECTOR, 20 * SECTOR);
    mPath[0] = 1;
    const mDv = new DataView(mPath.buffer, mPath.byteOffset, mPath.byteLength);
    mDv.setUint32(2, rootLba, false);
    mDv.setUint16(6, 1, false);

    // LBA 20: Root Directory
    const rootDir = iso.subarray(rootLba * SECTOR, (rootLba + 1) * SECTOR);
    let pos = 0;
    for (const rec of [
      makeDirRecord(new Uint8Array([0]), rootLba, SECTOR, true),
      makeDirRecord(new Uint8Array([1]), rootLba, SECTOR, true),
      makeDirRecord(enc.encode(`${GAME_ID};1`), elfLba, elfBytes.length, false),
      makeDirRecord(enc.encode("SYSTEM.CNF;1"), cnfLba, systemCnf.length, false),
    ]) {
      rootDir.set(rec, pos);
      pos += rec.length;
    }

    // LBA 21: SYSTEM.CNF
    iso.set(systemCnf, cnfLba * SECTOR);

    // LBA 22+: BANJ_000.01
    iso.set(elfBytes, elfLba * SECTOR);

    log(`Packaged bootable PS2 ISO9660 image (${(iso.length / 1048576).toFixed(2)} MiB, GameID ${GAME_ID})`);
    return iso;
  }

  function triggerDownload(bytes, filename) {
    const blob = new Blob([bytes], { type: "application/octet-stream" });
    const url = URL.createObjectURL(blob);
    const a = document.createElement("a");
    a.href = url;
    a.download = filename;
    document.body.appendChild(a);
    a.click();
    a.remove();
    setTimeout(() => URL.revokeObjectURL(url), 10000);
  }

  async function runBuild(asIso) {
    if (!currentRomZ64 || busy) return;
    busy = true;
    updateButtons();

    try {
      const use60fps = !!(el.opt60fps && el.opt60fps.checked);
      const useSpu2 = el.optSpu2 ? !!el.optSpu2.checked : true;
      const modeLabel = `${use60fps ? "50/60" : "25/30"} FPS, ${useSpu2 ? "SPU2 HW" : "SW"} audio`;
      setProgress(20, `Fetching & decompressing PS2 stub ELF (${modeLabel})…`);
      const stub = await fetchStubElf(use60fps, useSpu2);

      setProgress(60, "Injecting your ROM into .bkrom…");
      const elf = buildInjectedElf(stub, currentRomZ64);

      const suffix = `${use60fps ? "-60fps" : ""}${useSpu2 ? "" : "-swaudio"}`;
      if (asIso) {
        setProgress(85, "Generating bootable PS2 ISO9660 image…");
        const iso = buildPs2Iso(elf);
        const isoName = `banjo-kazooie-ps2${suffix}.iso`;
        setProgress(100, `Done! Downloading ${isoName}…`);
        triggerDownload(iso, isoName);
      } else {
        const elfName = `banjo${suffix}.elf`;
        setProgress(100, `Done! Downloading ${elfName}…`);
        triggerDownload(elf, elfName);
      }
      log("Build complete!");
    } catch (err) {
      log(`BUILD FAILED: ${err.message}`);
      el.logDetails.open = true;
      setProgress(0, `Error: ${err.message}`);
    } finally {
      busy = false;
      updateButtons();
    }
  }

  // Event wiring
  el.romInput.addEventListener("change", (e) => handleRomFile(e.target.files[0]));
  el.allowUnverified.addEventListener("change", updateButtons);
  el.btnElf.addEventListener("click", () => runBuild(false));
  el.btnIso.addEventListener("click", () => runBuild(true));

  ["dragenter", "dragover"].forEach((evt) => {
    el.dropzone.addEventListener(evt, (e) => {
      e.preventDefault();
      el.dropzone.classList.add("dragover");
    });
  });
  ["dragleave", "drop"].forEach((evt) => {
    el.dropzone.addEventListener(evt, (e) => {
      e.preventDefault();
      el.dropzone.classList.remove("dragover");
    });
  });
  el.dropzone.addEventListener("drop", (e) => {
    const file = e.dataTransfer?.files?.[0];
    if (file) handleRomFile(file);
  });

  loadBuildInfo();
})();
