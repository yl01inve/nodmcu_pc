/* WebAssembly front-end: presents the SAME ESP8266 API as sim/esp8266.js but is
   backed by the compiled Xtensa LX106 + ESP8266 core in sim/sim.wasm.
   The host page (VGA canvas, PS/2 keyboard UI, panels) is unchanged. */
(function (root) {
"use strict";

function ESPWasm(exp, opts) {
  opts = opts || {};
  this.exp = exp;
  this.W = opts.w || 320;
  this.H = opts.h || 240;
  this._bc = opts.ps2BitCycles || 60;
  this._hz = 80000000;                        /* CPU clock (80 MHz default, 160 MHz overclock) */
  exp.sim_set_ps2_bitcycles(this._bc);
  exp.sim_set_cpu_hz(this._hz);
  this.mem = new Uint8Array(exp.memory.buffer);
  this.fb = new Uint8Array(exp.memory.buffer, exp.sim_fb(), this.W * this.H);
  this.cpu = { halted: false, cycles: 0, pc: 0 };
  this.gpio_out = 0; this.gpio_en = 0; this.frames = 0;
  this.onPs2Line = null; this.onUartTx = null;
  var self = this;
  this.ps2 = { clk: 1, data: 1 };
  Object.defineProperty(this.ps2, "bitCycles", {
    get: function () { return self._bc; },
    set: function (v) { self._bc = v | 0; exp.sim_set_ps2_bitcycles(v | 0); }
  });
  exp.sim_init();
  this._sync();
}

var P = ESPWasm.prototype;

P._sync = function () {
  var e = this.exp;
  this.cpu.halted = !!e.sim_halted();
  this.cpu.cycles = e.sim_cycles() >>> 0;
  this.cpu.pc = e.sim_pc() >>> 0;
  this.gpio_out = e.sim_gpio_out() >>> 0;
  this.gpio_en = (e.sim_gpio_en ? e.sim_gpio_en() : 0) >>> 0;
  this.frames = e.sim_frames() | 0;
  this.ps2.clk = e.sim_ps2_clk() ? 1 : 0;
  this.ps2.data = e.sim_ps2_data() ? 1 : 0;
};

P.reset = function () { this.exp.sim_reset(); this.exp.sim_set_cpu_hz(this._hz); this._sync(); };

P.loadImage = function (bytes) {
  var e = this.exp;
  this.mem.set(bytes, e.sim_loadbuf());
  e.sim_load(bytes.length);
  this._sync();
  return true;
};

P.run = function (maxCycles) {
  this.exp.sim_run(maxCycles | 0);
  this._sync();
  return this.cpu.cycles;
};

/* CPU clock select: 80 MHz (default) or 160 MHz (overclock).  The strict VGA
   monitor keeps its own 25.175 MHz pixel clock, so the reported sync timing
   stays correct at either CPU rate. */
P.setCpuHz = function (hz) {
  this._hz = (hz >>> 0) || 80000000;
  this.exp.sim_set_cpu_hz(this._hz);
};

P.ps2Send = function (scancodes) {
  if (!Array.isArray(scancodes)) scancodes = [scancodes];
  for (var i = 0; i < scancodes.length; i++) this.exp.sim_ps2_send(scancodes[i] & 0xFF);
};

/* Strict VGA monitor model (independent reference). */
P.monEnable = function (on) { this.exp.sim_mon_set(on ? 1 : 0); };
P.monInfo = function () {
  var e = this.exp;
  return {
    locked: e.sim_mon_locked(), hfreq: e.sim_mon_hfreq() >>> 0, vfreq: e.sim_mon_vfreq() >>> 0,
    vlines: e.sim_mon_vlines() >>> 0, hticks: e.sim_mon_hticks() >>> 0,
    w: e.sim_mon_w(), h: e.sim_mon_h()
  };
};
P.monFb = function () {
  return new Uint8Array(this.exp.memory.buffer, this.exp.sim_mon_fb(), this.exp.sim_mon_w() * this.exp.sim_mon_h());
};

/* Strict UART + terminal bridge (bit-level serial line). */
P.uartEnable = function (on) { this.exp.sim_uart_set(on ? 1 : 0); };
P.uartBaud = function () { return this.exp.sim_uart_baud() >>> 0; };
P.uartTake = function () { return this.exp.sim_uart_take(); };      /* -1 when empty */
P.uartSend = function (c) { this.exp.sim_uart_send(c & 0xFF); };
P.uartInfo = function () {
  var e = this.exp;
  return {
    enabled: !!e.sim_uart_enabled(), baud: e.sim_uart_baud() >>> 0,
    txLine: e.sim_uart_tx_line() ? 1 : 0, rxLine: e.sim_uart_rx_line() ? 1 : 0,
    tx: e.sim_uart_tx_count() >>> 0, rx: e.sim_uart_rx_count() >>> 0
  };
};

/* ---------------- SD card model API (same shape as esp8266.js) ----------- */
P._sdStatus = function () {
  var e = this.exp;
  var ptr = e.sim_sd_status() >>> 0;
  var v = new Uint32Array(e.memory.buffer, ptr, 35);
  return {
    present: v[0], spi_mode: v[1], idle: v[2], initialized: v[3], crc_on: v[4],
    blocklen: v[5], size: v[6], blocks: v[7], pwr_clocks: v[8], init_countdown: v[9],
    read_multi: v[10], write_multi: v[11], write_state: v[12],
    sel: v[13], cs: v[14], sck: v[15], mosi: v[16], miso: v[17], contention: v[18],
    cmd_count: v[19], read_blocks: v[20], write_blocks: v[21], erase_count: v[22],
    crc_errors: v[23], illegal_count: v[24],
    last_cmd: v[25], last_acmd: v[26], last_arg: v[27], last_r1: v[28],
    last_block: v[29], last_data_result: v[30], erase_start: v[31], erase_end: v[32],
    log_seq: v[33], log_count: v[34]
  };
};
P.sdInfo = function () { return this._sdStatus(); };
P.sdLogs = function (limit) {
  var e = this.exp;
  if (limit == null) limit = 16;
  var ptr = e.sim_sd_logs(limit | 0) >>> 0;
  var n = e.sim_sd_log_count() >>> 0;
  var v = new Uint32Array(e.memory.buffer, ptr, n * 5);
  var out = [];
  for (var i = 0; i < n; i++)
    out.push({ cmd: v[i * 5], flags: v[i * 5 + 1], arg: v[i * 5 + 2], r1: v[i * 5 + 3], block: v[i * 5 + 4] });
  return out;
};
P.sdSize = function () { return this.exp.sim_sd_size() >>> 0; };
P.sdSetPresent = function (on) {
  this.exp.sim_sd_set_present(on ? 1 : 0);
  this._sync();
};
P.sdFormat = function () { this.exp.sim_sd_format(); this._sync(); };
P.sdPowerCycle = function () { this.exp.sim_sd_power_cycle(); this._sync(); };
P.sdLoadImage = function (bytes) {
  var e = this.exp;
  var ptr = e.sim_sd_mem() >>> 0, size = e.sim_sd_size() >>> 0;
  if (!(bytes instanceof Uint8Array)) bytes = new Uint8Array(bytes || []);
  var mem = new Uint8Array(e.memory.buffer, ptr, size);
  mem.fill(0);
  var n = Math.min(bytes.length, size);
  mem.set(bytes.subarray(0, n), 0);
  e.sim_sd_load_done();
  this._sync();
  return true;
};
P.sdExportImage = function () {
  var e = this.exp;
  var ptr = e.sim_sd_mem() >>> 0, size = e.sim_sd_size() >>> 0;
  return new Uint8Array(new Uint8Array(e.memory.buffer, ptr, size));
};

/* Timing-strict readout: the firmware's real HSYNC/VSYNC edge timing. */
P.vgaTiming = function () {
  var e = this.exp, cpu = this._hz;
  var hp = e.sim_hsync_period() >>> 0, vp = e.sim_vsync_period() >>> 0;
  return {
    hsyncPeriod: hp, vsyncPeriod: vp,
    hsyncLow: e.sim_hsync_low() >>> 0,
    lines: e.sim_lines_per_frame() >>> 0,
    hsyncHz: hp ? cpu / hp : 0,
    vsyncHz: vp ? cpu / vp : 0
  };
};

root.WASM = root.WASM || {};

/* Instantiate sim/sim.wasm and return { ESP8266, exports } via a Promise. */
root.WASM.instantiate = function (url) {
  var env = {
    ps2_edge: function (clk, data) {
      var s = root.NODMCU_SIM;
      if (s && s.esp && s.esp.onPs2Line) s.esp.onPs2Line(clk, data);
    },
    uart_tx: function (b) {
      var s = root.NODMCU_SIM;
      if (s && s.esp && s.esp.onUartTx) s.esp.onUartTx(b);
    }
  };
  var fetched = (typeof fetch !== "undefined")
    ? fetch(url).then(function (r) { if (!r.ok) throw new Error("HTTP " + r.status); return r.arrayBuffer(); })
    : Promise.resolve(require("fs").readFileSync(url.replace(/\?.*$/, "")));
  return fetched
    .then(function (buf) { return WebAssembly.instantiate(buf, { env: env }); })
    .then(function (res) {
      var exp = (res.instance || res).exports;
      return {
        exports: exp,
        ESP8266: function (opts) { return new ESPWasm(exp, opts); }
      };
    });
};

if (typeof module !== "undefined") module.exports = root.WASM;
})(typeof window !== "undefined" ? window : (typeof globalThis !== "undefined" ? globalThis : this));
