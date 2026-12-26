/* ESP8266 (NodeMCU) system: memory bus, GPIO/TIMER/UART peripherals, and a
   pin-level VGA (3-bit DAC + HSYNC/VSYNC) and PS/2 keyboard model per the
   hardware design. Executes real firmware machine code via the Xtensa core. */
(function (root) {
"use strict";
var Xtensa = (typeof require !== "undefined") ? require("./xtensa.js").Xtensa : root.Xtensa;
var SDCard = (typeof require !== "undefined") ? require("./sdcard.js").SDCard : root.SDCard;

var DRAM_BASE = 0x3FFE8000, DRAM_SIZE = 0x18000;      // 96 KiB
var IRAM_BASE = 0x40100000, IRAM_SIZE = 0x10000;      // 64 KiB
var ROM_BASE = 0x40000000, ROM_SIZE = 0x70000;
var FLASH_BASE = 0x40200000, FLASH_MAX = 0x100000;    // 1 MiB

function System(opts) {
  opts = opts || {};
  this.W = opts.w || 320;
  this.H = opts.h || 240;
  this.cpu = new Xtensa(this);
  this.dram = new Uint8Array(DRAM_SIZE);
  this.iram = new Uint8Array(IRAM_SIZE);
  this.flash = new Uint8Array(FLASH_MAX);
  this.fb = new Uint8Array(this.W * this.H);          // color indices 0..7
  this.booted = false;
  this.resetPc = IRAM_BASE;

  /* GPIO */
  this.gpio_out = 0; this.gpio_en = 0; this.gpio_in_ext = 0x5; // external inputs (PS/2)
  /* TIMER FRC1 */
  this.frc1 = { load: 0, ctrl: 0, count: 0, int: 0 }; this.frc1Acc = 0;
  this.frc2 = { load: 0, ctrl: 0, count: 0, int: 0 };
  /* UART (strict, bit-level; APB reference clock 80 MHz) */
  this.uart = {
    enabled: true, clkdiv: 0, baud: 115200,
    etx: { q: [], active: false, bit: 0, sh: 0, acc: 0, line: 1, done: 0 },   /* ESP TX   */
    trx: { state: 0, scnt: 0, acc: 0, dbit: 0, prev: 1, sh: 0, q: [], done: 0 }, /* term RX */
    ttx: { q: [], active: false, bit: 0, sh: 0, acc: 0, line: 1, done: 0 },   /* term TX  */
    erx: { state: 0, scnt: 0, acc: 0, dbit: 0, prev: 1, sh: 0, q: [], done: 0 } /* ESP RX  */
  };
  this.io = {};

  /* VGA beam */
  this.beamX = 0; this.beamY = -1;
  this.hsync = 1; this.vsync = 1;                    // idle high
  this.vsyncActive = false;
  this.frames = 0;
  this.pixels = 0;

  /* PS/2 keyboard (device drives CLK/DATA; GPIO0=CLK, GPIO2=DATA) */
  this.ps2 = {
    clk: 1, data: 1, queue: [], bits: [], bitIdx: -1, tick: 0, gap: 0,
    bitCycles: opts.ps2BitCycles || 60, samples: []
  };

  /* interrupt lines (unused for now; firmware polls) */
  this.irq = 0;

  /* SD card on the shared GPIO bus (GPIO16 selects VGA vs SD) */
  this.sd = new SDCard();
  this._sdSyncBus();
}

/* ---------------- memory bus ---------------- */
System.prototype.rd8 = function (a) {
  a >>>= 0;
  if (a >= DRAM_BASE && a < DRAM_BASE + DRAM_SIZE) return this.dram[a - DRAM_BASE];
  if (a >= IRAM_BASE && a < IRAM_BASE + IRAM_SIZE) return this.iram[a - IRAM_BASE];
  if (a >= FLASH_BASE && a < FLASH_BASE + FLASH_MAX) return this.flash[a - FLASH_BASE];
  if (a >= ROM_BASE && a < ROM_BASE + ROM_SIZE) return 0;
  if (a >= 0x60000000) { var iv = this.ioRead(a & ~3, 32) >>> 0; return (iv >>> ((a & 3) * 8)) & 0xFF; }
  return 0;
};
System.prototype.rd16 = function (a) {
  a >>>= 0;
  if (a >= 0x60000000) { var iv = this.ioRead(a & ~3, 32) >>> 0; return (iv >>> ((a & 3) * 8)) & 0xFFFF; }
  return (this.rd8(a) | (this.rd8(a + 1) << 8)) & 0xFFFF;
};
System.prototype.rd32 = function (a) {
  a >>>= 0;
  if (a >= 0x60000000) return this.ioRead(a, 32) >>> 0;
  return (this.rd8(a) | (this.rd8(a + 1) << 8) | (this.rd8(a + 2) << 16) | (this.rd8(a + 3) << 24)) >>> 0;
};
System.prototype.wr8 = function (a, v) {
  a >>>= 0; v &= 0xFF;
  if (a >= DRAM_BASE && a < DRAM_BASE + DRAM_SIZE) { this.dram[a - DRAM_BASE] = v; return; }
  if (a >= IRAM_BASE && a < IRAM_BASE + IRAM_SIZE) { this.iram[a - IRAM_BASE] = v; return; }
  if (a >= FLASH_BASE && a < FLASH_BASE + FLASH_MAX) { this.flash[a - FLASH_BASE] = v; return; }
  if (a >= 0x60000000) return this.ioWrite(a, v);
};
System.prototype.wr16 = function (a, v) { this.wr8(a, v & 0xFF); this.wr8(a + 1, (v >> 8) & 0xFF); };
System.prototype.wr32 = function (a, v) {
  a >>>= 0; v >>>= 0;
  if (a >= 0x60000300 && a < 0x60000340) {           /* GPIO fast path */
    var off = (a - 0x60000300) >> 2;
    if (off === 0) { this._gpioSet(v, true); return; }        // GPIO_OUT  (emits a pixel)
    if (off === 1) { this._gpioSet(this.gpio_out | v, false); return; } // W1TS
    if (off === 2) { this._gpioSet(this.gpio_out & ~v, false); return; }// W1TC
    this._gpioReg(off, v); return;
  }
  if (a >= 0x60000600 && a <= 0x6000062C) { this.ioWrite32(a, v); return; }
  if (a >= 0x60000000 && a < 0x60000060) { this.ioWrite32(a, v); return; }
  this.wr8(a, v & 0xFF); this.wr8(a + 1, (v >> 8) & 0xFF);
  this.wr8(a + 2, (v >> 16) & 0xFF); this.wr8(a + 3, (v >> 24) & 0xFF);
};
/* streamlined GPIO output update: sync-edge detection + pixel emission */
System.prototype._busSel = function () {
  return (this.gpio_out & this.gpio_en & (1 << 16)) !== 0;
};
System.prototype._vgaOut = function () {
  var out = this.gpio_out, en = this.gpio_en;
  var rgb = (out & en) & 0xE000;
  if (this._busSel()) rgb = 0;
  return ((out & ~0xE000) | rgb) >>> 0;
};
System.prototype._vgaColor = function (out, en) {
  var sel = (out & en & (1 << 16)) !== 0;
  var rgb = sel ? 0 : ((out & en) & 0xE000);
  return ((rgb >> 13) & 1) | (((rgb >> 14) & 1) << 1) | (((rgb >> 15) & 1) << 2);
};
System.prototype._sdSyncBus = function () {
  var sel = this._busSel(), host = this.gpio_out & this.gpio_en;
  var cs = sel ? ((host >>> 15) & 1) : 1;
  var sck = sel ? ((host >>> 14) & 1) : 0;
  var mosi = sel ? ((host >>> 13) & 1) : 1;
  var contention = sel && ((this.gpio_en >>> 12) & 1);
  this.sd.setPins(sel ? 1 : 0, cs, sck, mosi, contention ? 1 : 0);
  var miso = sel ? this.sd.doLine() : 0;
  this.gpio_in_ext = ((this.gpio_in_ext & 0x5) | (miso << 12)) >>> 0;
};
System.prototype._gpioSet = function (cur, wroteOut) {
  var prev = this.gpio_out; this.gpio_out = cur >>> 0;
  if ((prev & 0x20) && !(cur & 0x20)) { this.beamX = 0; this.beamY++; }
  if ((prev & 0x10) && !(cur & 0x10)) { this.beamX = 0; this.beamY = -1; this.vsyncActive = true; this.frames++; }
  this.hsync = (cur >> 5) & 1; this.vsync = (cur >> 4) & 1;
  if (wroteOut) {
    var idx = this._vgaColor(cur, this.gpio_en);
    if (this.beamY >= 0 && this.beamY < this.H && this.beamX < this.W)
      this.fb[this.beamY * this.W + this.beamX] = idx;
    this.beamX++; this.pixels++;
  }
  this._sdSyncBus();
};

/* ---------------- IO: GPIO / TIMER / UART ---------------- */
System.prototype.ioRead = function (a, sz) {
  if (a >= 0x60000300 && a < 0x60000340) {           // GPIO
    var o = (a - 0x60000300) >> 2;
    switch (o) {
      case 0x00: return this._rd32(this.gpio_out);
      case 0x03: return this._rd32(this.gpio_en);
      case 0x06: return this._rd32((this.gpio_out & this.gpio_en) | (this.gpio_in_ext & ~this.gpio_en));
      default: return 0;
    }
  }
  if (a >= 0x60000600 && a < 0x60000640) {           // TIMER FRC1/FRC2
    var r = a - 0x60000600;
    if (r === 0x00) return this._rd32(this.frc1.load);
    if (r === 0x04) return this._rd32(this.frc1.count >>> 0);
    if (r === 0x20) return this._rd32(this.frc2.load);
    if (r === 0x24) return this._rd32(this.frc2.count >>> 0);
    return 0;
  }
  if (a >= 0x60000000 && a < 0x60000060) {
    var off = a - 0x60000000;
    if (off === 0x00) return this._rd32(this._uartFifoRead());
    if (off === 0x1C) return this._rd32(this._uartStatus());
    return 0;
  }
  return this.io[a] || 0;
};
System.prototype.ioWrite = function (a, v) {
  if (a >= 0x60000300 && a < 0x60000340) { this._gpioReg((a - 0x60000300) >> 2, v); return; }
  if (a >= 0x60000600 && a < 0x60000640) { this._timerReg(a, v); return; }
  if (a >= 0x60000000 && a < 0x60000060) { this._uartReg(a, v); return; }
  this.io[a] = v;
};
System.prototype.ioWrite32 = function (a, v) {
  if (a >= 0x60000300 && a < 0x60000340) { this._gpioReg((a - 0x60000300) >> 2, v >>> 0); return; }
  if (a >= 0x60000600 && a < 0x60000640) { this._timerReg(a, v >>> 0); return; }
  if (a >= 0x60000000 && a < 0x60000060) { this._uartReg(a, v >>> 0); return; }
  this.io[a] = v >>> 0;
};
System.prototype._rd32 = function (v) { return v >>> 0; };

System.prototype._gpioReg = function (off, v) {
  v = v >>> 0;
  var prev = this.gpio_out, wroteOut = false;
  switch (off) {
    case 0x00: this.gpio_out = v; wroteOut = true; break; // GPIO_OUT (direct)
    case 0x01: this.gpio_out |= v; break;            // GPIO_OUT_W1TS
    case 0x02: this.gpio_out &= ~v; break;           // GPIO_OUT_W1TC
    case 0x03: this.gpio_en = v; break;              // GPIO_ENABLE
    case 0x04: this.gpio_en |= v; break;             // GPIO_ENABLE_W1TS
    case 0x05: this.gpio_en &= ~v; break;            // GPIO_ENABLE_W1TC
    default: break;                                  // status regs ignored
  }
  var cur = this.gpio_out;
  /* sync edges (active low): detect 1->0 */
  if ((prev & (1 << 5)) && !(cur & (1 << 5))) this._hsyncEdge(cur);
  if ((prev & (1 << 4)) && !(cur & (1 << 4))) this._vsyncEdge(cur);
  this.hsync = (cur >> 5) & 1; this.vsync = (cur >> 4) & 1;
  /* a write to GPIO_OUT represents one emitted pixel (sync uses W1TS/W1TC) */
  if (wroteOut) this._vgaPixel(cur);
  this._sdSyncBus();
};

System.prototype._vgaPixel = function (cur) {
  var idx = this._vgaColor(cur, this.gpio_en);
  if (this.beamY >= 0 && this.beamY < this.H && this.beamX < this.W)
    this.fb[this.beamY * this.W + this.beamX] = idx;
  this.beamX++; this.pixels++;
};
System.prototype._hsyncEdge = function (cur) {
  this.beamX = 0; this.beamY++;
};
System.prototype._vsyncEdge = function (cur) {
  this.beamX = 0; this.beamY = -1;                   // first HSYNC -> line 0
  this.vsyncActive = true; this.frames++;
};

System.prototype._timerReg = function (a, v) {
  var r = a - 0x60000600;
  var p1 = (r < 0x20);
  var t = p1 ? this.frc1 : this.frc2;
  var o = r & 0x1F;
  if (o === 0x00) t.load = v >>> 0;
  else if (o === 0x04) t.count = v >>> 0;
  else if (o === 0x08) { t.ctrl = v >>> 0; t.count = t.load; if (p1) this.frc1Acc = 0; }
  else if (o === 0x0C) { t.int = v >>> 0; if (p1 && (v & 1)) this.cpu.irqPending = false; }
};

System.prototype._uartReg = function (a, v) {
  var off = a - 0x60000000;
  if (off === 0x00) this._uartFifoWrite(v & 0xFF);   // UART_FIFO write -> TX
  else if (off === 0x14) { this.uart.clkdiv = v >>> 0; this._uartRecompute(); }
};

/* ---------------- strict UART (bit-level) + terminal bridge --------------- */
System.prototype._uartRecompute = function () {
  var d = this.uart.clkdiv & 0xFFFFF;
  this.uart.baud = d ? Math.floor(80000000 / d) : 115200;
  if (!this.uart.baud) this.uart.baud = 115200;
};
System.prototype._uartFifoWrite = function (b) {
  var u = this.uart;
  if (!u.enabled) { if (u.trx.q.length < 8192) u.trx.q.push(b); u.etx.done++; return; }
  u.etx.q.push(b);
};
System.prototype._uartFifoRead = function () {
  var u = this.uart; return u.erx.q.length ? (u.erx.q.shift() & 0xFF) : 0;
};
System.prototype._uartStatus = function () {
  var u = this.uart;
  var rxc = u.erx.q.length & 0xFF;
  var txc = (u.etx.q.length + (u.etx.active ? 1 : 0)) & 0xFF;
  return (rxc | (txc << 16)) >>> 0;
};
System.prototype._txBit = function (t) {              // one bit time of a transmitter
  if (!t.active) {
    if (!t.q.length) { t.line = 1; return; }
    t.sh = t.q.shift() & 0xFF; t.active = true; t.bit = 0; t.line = 0;   // start bit
    return;
  }
  t.bit++;
  if (t.bit <= 8) t.line = (t.sh >> (t.bit - 1)) & 1; // data LSB first
  else if (t.bit === 9) t.line = 1;                   // stop bit
  else { t.active = false; t.line = 1; t.done++; }
};
System.prototype._txCycle = function (t) {
  t.acc += this.uart.baud;
  if (t.acc < 80000000) return;
  t.acc -= 80000000; this._txBit(t);
};
System.prototype._rxTick = function (r, line) {
  if (r.state === 0) { if (r.prev === 1 && line === 0) { r.state = 1; r.scnt = 0; } }
  else if (r.state === 1) {                            // mid of start bit
    r.scnt++;
    if (r.scnt >= 8) { if (line === 0) { r.state = 2; r.scnt = 0; r.dbit = 0; r.sh = 0; } else r.state = 0; }
  } else if (r.state === 2) {                          // 8 data bits
    r.scnt++;
    if (r.scnt >= 16) { r.scnt = 0; if (line) r.sh |= (1 << r.dbit); if (++r.dbit === 8) r.state = 3; }
  } else {                                             // stop bit
    r.scnt++;
    if (r.scnt >= 16) { r.scnt = 0; if (line === 1) { if (r.q.length < 8192) r.q.push(r.sh); r.done++; } r.state = 0; }
  }
  r.prev = line;
};
System.prototype._rxCycle = function (r, line) {
  r.acc += this.uart.baud * 16;
  if (r.acc < 80000000) { r.prev = line; return; }
  r.acc -= 80000000; this._rxTick(r, line);
};
System.prototype._uartAdvance = function () {
  var u = this.uart; if (!u.enabled) return;
  this._txCycle(u.etx); this._rxCycle(u.trx, u.etx.line);
  this._txCycle(u.ttx); this._rxCycle(u.erx, u.ttx.line);
};
System.prototype._uartReset = function () {
  var u = this.uart;
  u.clkdiv = 0; this._uartRecompute();
  u.etx.q = []; u.etx.active = false; u.etx.bit = 0; u.etx.acc = 0; u.etx.line = 1; u.etx.done = 0;
  u.trx.state = 0; u.trx.scnt = 0; u.trx.acc = 0; u.trx.prev = 1; u.trx.sh = 0; u.trx.q = []; u.trx.done = 0;
  u.ttx.q = []; u.ttx.active = false; u.ttx.bit = 0; u.ttx.acc = 0; u.ttx.line = 1; u.ttx.done = 0;
  u.erx.state = 0; u.erx.scnt = 0; u.erx.acc = 0; u.erx.prev = 1; u.erx.sh = 0; u.erx.q = []; u.erx.done = 0;
};
/* public API (same shape as the WASM front-end) */
System.prototype.uartEnable = function (on) { this.uart.enabled = on ? true : false; };
System.prototype.uartBaud = function () { return this.uart.baud; };
System.prototype.uartTake = function () { var u = this.uart; return u.trx.q.length ? (u.trx.q.shift() & 0xFF) : -1; };
System.prototype.uartSend = function (c) {
  var u = this.uart;
  if (!u.enabled) { if (u.erx.q.length < 8192) u.erx.q.push(c & 0xFF); u.erx.done++; return; }
  u.ttx.q.push(c & 0xFF);
};
System.prototype.uartInfo = function () {
  var u = this.uart;
  return { enabled: u.enabled, baud: u.baud, txLine: u.etx.line, rxLine: u.ttx.line, tx: u.etx.done, rx: u.erx.done };
};

/* ---------------- SD card host API (same shape as wasm-esp.js) ----------- */
System.prototype.sdInfo = function () { return this.sd.info(); };
System.prototype.sdLogs = function (limit) { return this.sd.getLogs(limit); };
System.prototype.sdSize = function () { return this.sd.size; };
System.prototype.sdSetPresent = function (on) {
  this.sd.setPresent(on);
  this._sdSyncBus();
};
System.prototype.sdFormat = function () { this.sd.format(); this._sdSyncBus(); };
System.prototype.sdPowerCycle = function () { this.sd.powerCycle(); this._sdSyncBus(); };
System.prototype.sdLoadImage = function (bytes) { this.sd.loadImage(bytes); this._sdSyncBus(); return true; };
System.prototype.sdExportImage = function () { return this.sd.exportImage(); };

/* ---------------- PS/2 keyboard device (drives CLK=GPIO0, DATA=GPIO2) ------
 * Bytes are queued and transmitted one Set-2 frame at a time (start 0, 8 data
 * LSB-first, odd parity, stop 1) with an idle-high gap between frames. */
System.prototype.ps2Send = function (scancodes) {
  if (!Array.isArray(scancodes)) scancodes = [scancodes];
  for (var i = 0; i < scancodes.length; i++) this.ps2.queue.push(scancodes[i] & 0xFF);
};
System.prototype._ps2Frame = function (sc) {
  var bits = [0], i, parity = 1;
  for (i = 0; i < 8; i++) { var b = (sc >> i) & 1; bits.push(b); parity ^= b; }
  bits.push(parity); bits.push(1);
  return bits;
};
System.prototype._ps2Tick = function () {
  var p = this.ps2;
  p.tick++;
  if (p.bitIdx < 0) {                                /* idle line (High) */
    p.clk = 1; p.data = 1; this._setPs2Input();
    if (p.queue.length) {
      if (p.gap > 0) { p.gap--; return; }            /* inter-frame gap */
      p.bits = this._ps2Frame(p.queue.shift());
      p.bitIdx = 0; p.tick = 0;
    }
    return;
  }
  /* one bit per bitCycles, clock idles high, data valid on falling edge */
  var phase = p.tick % p.bitCycles;
  var cur = p.bits[p.bitIdx];
  p.data = cur;
  p.clk = (phase < p.bitCycles / 2) ? 0 : 1;         // clock low half
  if (phase === 0) p.samples.push(cur);
  if (p.tick % p.bitCycles === p.bitCycles - 1) {
    p.bitIdx++;
    if (p.bitIdx >= p.bits.length) { p.bitIdx = -1; p.bits = []; p.clk = 1; p.data = 1; p.gap = p.bitCycles; }
  }
  /* expose to GPIO_IN: CLK=bit0, DATA=bit2 */
  this._setPs2Input();
};
System.prototype._setPs2Input = function () {
  var p = this.ps2, v = (p.clk ? 1 : 0) | (p.data ? (1 << 2) : 0);
  if (v !== (this.gpio_in_ext & 0x5)) {
    this.gpio_in_ext = ((this.gpio_in_ext & ~0x5) | v) >>> 0;
    if (this.onPs2Line) this.onPs2Line(p.clk, p.data);
  }
};

/* ---------------- boot / run ---------------- */
System.prototype.reset = function () {
  this.dram.fill(0); this.iram.fill(0); this.fb.fill(0);
  this.gpio_out = 0; this.gpio_en = 0; this.gpio_in_ext = 0x5;
  this.beamX = 0; this.beamY = -1; this.vsyncActive = false; this.frames = 0;
  this.frc1 = { load: 0, ctrl: 0, count: 0, int: 0 }; this.frc1Acc = 0;
  this.frc2 = { load: 0, ctrl: 0, count: 0, int: 0 };
  this._uartReset();
  this.ps2.queue = []; this.ps2.bits = []; this.ps2.bitIdx = -1; this.ps2.tick = 0; this.ps2.gap = 0;
  this.ps2.clk = 1; this.ps2.data = 1;
  this.sd.powerCycle();
  this._sdSyncBus();
  this.cpu.reset(this.resetPc);
  this.booted = false;
};

System.prototype.loadImage = function (bytes) {
  if (bytes[0] === 0xE9) {                           // ESP8266 image
    var n = bytes[1], off = 4, segs = [], i;
    for (i = 0; i < n; i++) {
      var addr = (bytes[off] | (bytes[off + 1] << 8) | (bytes[off + 2] << 16) | (bytes[off + 3] << 24)) >>> 0;
      var len = (bytes[off + 4] | (bytes[off + 5] << 8) | (bytes[off + 6] << 16) | (bytes[off + 7] << 24)) >>> 0;
      segs.push([addr, len]); off += 8;
    }
    for (i = 0; i < n; i++) {
      var a = segs[i][0], l = segs[i][1];
      for (var k = 0; k < l; k++) this.wr8(a + k, bytes[off + k]);
      off += l;
    }
    this.resetPc = IRAM_BASE;
    return true;
  }
  /* raw flat image -> IRAM base */
  for (var j = 0; j < bytes.length; j++) this.iram[j] = bytes[j];
  this.resetPc = IRAM_BASE;
  return true;
};

System.prototype.run = function (maxCycles) {
  var c = this.cpu, p = this.ps2;
  var end = c.cycles + maxCycles;
  while (!c.halted && c.cycles < end) {
    c.step();
    if (p.bitIdx >= 0 || p.queue.length || p.gap > 0) this._ps2Tick();
    else p.tick++;
    this._uartAdvance();
    var fc = this.frc1;
    if (fc.ctrl & 0x80) {                            /* FRC1 enabled */
      var dv = (fc.ctrl & 0xF) === 1 ? 16 : (fc.ctrl & 0xF) >= 2 ? 256 : 1;
      if (++this.frc1Acc >= dv) {
        this.frc1Acc = 0;
        if (fc.count === 0) { c.irqPending = true;
          if (fc.ctrl & 0x40) fc.count = fc.load; else fc.ctrl &= ~0x80; }
        else fc.count--;
      }
    }
    this.frc2.count++;
  }
  return c.cycles;
};

root.ESP8266 = System;
})(typeof module !== "undefined" ? module.exports : (window.ESP = window.ESP || {}));
