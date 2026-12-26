/* Strict SD card model (SPI mode, 4 MiB SDSC) for the NodeMCU PC simulator.
 *
 * Hardware bus (see hardwaredesign.html):
 *   GPIO13 = SD MOSI (shared with VGA RED)   GPIO14 = SD SCK (VGA GREEN)
 *   GPIO15 = SD CS_n (VGA BLUE)              GPIO16 = SEL (0=VGA, 1=SD)
 *   GPIO12 = SD MISO/DO through 74LVC244A bank (output disabled when SEL=0)
 *
 * The card is a bit-level SPI slave: it samples MOSI on rising SCK, shifts
 * DO on falling SCK, needs 74 power-up clocks with CS high, answers commands
 * with NCR/R1/R3/R7/R2 and data tokens, checks CRC7/CRC16 when CRC is on, and
 * stores 4 MiB in a real SDSC (CSD v1.0, CCS=0) byte-addressed image
 * (default: blank FAT16 superfloppy).
 */
(function (root) {
"use strict";

var SIZE = 4 * 1024 * 1024;
var BLOCKS = SIZE / 512;
var INIT_CLOCKS = 2048;    /* busy clocks after the first ACMD41 */
var LOG_MAX = 16;

function crc7Bytes(bytes, n) {
  var crc = 0, i, j, b, bit;
  for (i = 0; i < n; i++) {
    b = bytes[i];
    for (j = 7; j >= 0; j--) {
      bit = ((b >> j) & 1) ^ ((crc >> 6) & 1);
      crc = (crc << 1) & 0x7F;
      if (bit) crc ^= 0x09;
    }
  }
  return crc & 0x7F;
}
function crc16Update(crc, b) {
  crc = (crc ^ (b << 8)) & 0xFFFF;
  for (var i = 0; i < 8; i++)
    crc = (crc & 0x8000) ? (((crc << 1) ^ 0x1021) & 0xFFFF) : ((crc << 1) & 0xFFFF);
  return crc & 0xFFFF;
}
function crc16Bytes(bytes, off, len) {
  var c = 0;
  for (var i = 0; i < len; i++) c = crc16Update(c, bytes[off + i]);
  return c & 0xFFFF;
}
function putBits(bits, hi, lo, val) {
  for (var p = lo; p <= hi; p++) if ((val >>> (p - lo)) & 1) bits[127 - p] = 1;
}
function bitsToBytes(bits) {
  var out = [], i, j, v;
  for (i = 0; i < 16; i++) {
    v = 0;
    for (j = 0; j < 8; j++) v = (v << 1) | bits[i * 8 + j];
    out.push(v);
  }
  return out;
}
function buildCid() {
  var bits = [], i, b;
  for (i = 0; i < 128; i++) bits.push(0);
  putBits(bits, 127, 120, 0x03);            /* MID 03 */
  putBits(bits, 119, 104, 0x5344);          /* OEM "SD" */
  var name = [0x53,0x44,0x45,0x4D,0x55];    /* "SDEMU" */
  for (i = 0; i < 5; i++) putBits(bits, 103 - i * 8, 96 - i * 8, name[i]);
  putBits(bits, 63, 56, 0x10);              /* revision 1.0 */
  putBits(bits, 55, 24, 0x4E4F444D);        /* serial "NODM" */
  putBits(bits, 19, 8, (12 << 8) | 26);     /* 2026-12 */
  b = bitsToBytes(bits);
  b[15] = (crc7Bytes(b, 15) << 1) | 1;
  return b;
}
function buildCsd() {
  var bits = [], i, b;
  for (i = 0; i < 128; i++) bits.push(0);
  putBits(bits, 127, 126, 0);               /* CSD v1.0 */
  putBits(bits, 119, 112, 0x0E);            /* TAAC 1 ms */
  putBits(bits, 111, 104, 0x00);            /* NSAC */
  putBits(bits, 103, 96, 0x32);             /* 25 MHz */
  putBits(bits, 95, 84, 0x5B5);             /* CCC */
  putBits(bits, 83, 80, 9);                 /* READ_BL_LEN 512 */
  putBits(bits, 79, 79, 1);                 /* READ_BL_PARTIAL */
  putBits(bits, 78, 78, 1);                 /* WRITE_BLK_MISALIGN */
  putBits(bits, 77, 77, 1);                 /* READ_BLK_MISALIGN */
  putBits(bits, 76, 76, 0);                 /* DSR_IMP */
  putBits(bits, 73, 62, 2047);              /* C_SIZE: 4 MiB */
  putBits(bits, 61, 59, 3);                 /* VDD_R_CURR_MIN */
  putBits(bits, 58, 56, 4);                 /* VDD_R_CURR_MAX */
  putBits(bits, 55, 53, 3);                 /* VDD_W_CURR_MIN */
  putBits(bits, 52, 50, 4);                 /* VDD_W_CURR_MAX */
  putBits(bits, 49, 47, 0);                 /* C_SIZE_MULT */
  putBits(bits, 46, 46, 1);                 /* ERASE_BLK_EN */
  putBits(bits, 45, 39, 0x7F);              /* SECTOR_SIZE */
  putBits(bits, 38, 32, 0);                 /* WP_GRP_SIZE */
  putBits(bits, 31, 31, 0);                 /* WP_GRP_ENABLE */
  putBits(bits, 28, 26, 2);                 /* R2W_FACTOR x4 */
  putBits(bits, 25, 22, 9);                 /* WRITE_BL_LEN 512 */
  putBits(bits, 21, 21, 1);                 /* WRITE_BL_PARTIAL */
  putBits(bits, 15, 15, 0);                 /* FILE_FORMAT_GRP */
  putBits(bits, 14, 14, 0);                 /* COPY */
  putBits(bits, 13, 13, 0);                 /* PERM_WRITE_PROTECT */
  putBits(bits, 12, 12, 0);                 /* TMP_WRITE_PROTECT */
  putBits(bits, 11, 10, 0);                 /* FILE_FORMAT FAT */
  b = bitsToBytes(bits);
  b[15] = (crc7Bytes(b, 15) << 1) | 1;
  return b;
}
var CID_BYTES = buildCid();
var CSD_BYTES = buildCsd();

function w16(m, o, v) { m[o] = v & 0xFF; m[o + 1] = (v >>> 8) & 0xFF; }
function w32(m, o, v) {
  m[o] = v & 0xFF; m[o + 1] = (v >>> 8) & 0xFF;
  m[o + 2] = (v >>> 16) & 0xFF; m[o + 3] = (v >>> 24) & 0xFF;
}

function SDCard(opts) {
  opts = opts || {};
  this.mem = new Uint8Array(SIZE);
  this.size = SIZE;
  this.blocks = BLOCKS;
  this.wr_buf = new Uint8Array(512);
  this.present = true;
  this.contention = 0;
  this.sel = 0;
  this.pin_cs = 1; this.pin_sck = 0; this.pin_mosi = 1;
  this.prev_cs = 1; this.prev_sck = 0;
  this.log_ring = [];
  for (var i = 0; i < LOG_MAX; i++)
    this.log_ring.push({ cmd: 0, flags: 0, arg: 0, r1: 0, block: 0 });
  this.log_seq = 0;
  this._resetProtocol();
  this._clearStats();
  this.formatMemory();
  if (opts.blank) this.mem.fill(0);
}

SDCard.prototype._resetProtocol = function () {
  this.spi_mode = false;
  this.idle = false;
  this.initialized = false;
  this.pwr_clocks = 0;
  this.init_started = false;
  this.init_countdown = 0;
  this.app_cmd = false;
  this.crc_on = false;
  this.blocklen = 512;
  this.read_multi = false;
  this.read_next_addr = 0;
  this.write_multi = false;
  this.write_state = 0;
  this.write_addr = 0;
  this.wr_off = 0;
  this.wr_crc = 0;
  this.wr_crc_rx = [];
  this.erase_start = -1;
  this.erase_end = -1;
  this.in_bits = 0;
  this.in_byte = 0;
  this.cmd_buf = [];
  this.outq = [];
  this.out_active = false;
  this.out_cur = 0;
  this.out_idx = 0;
  this.if_cond_ok = false;
  this.last_cmd = 0;
  this.last_acmd = 0;
  this.last_arg = 0;
  this.last_r1 = 0;
  this.last_block = 0;
  this.last_data_result = 0;
};

SDCard.prototype._clearStats = function () {
  this.cmd_count = 0;
  this.read_blocks = 0;
  this.write_blocks = 0;
  this.erase_count = 0;
  this.crc_errors = 0;
  this.illegal_count = 0;
};

SDCard.prototype._resetAll = function () {
  this._resetProtocol();
  this._clearStats();
  this.log_seq = 0;
  this.log_count = 0;
  this.contention = 0;
  this.prev_cs = 1; this.prev_sck = 0;
  this.pin_cs = 1; this.pin_sck = 0; this.pin_mosi = 1;
  for (var i = 0; i < LOG_MAX; i++)
    this.log_ring[i] = { cmd: 0, flags: 0, arg: 0, r1: 0, block: 0 };
};

SDCard.prototype.powerCycle = function () {
  this._resetAll();
};

SDCard.prototype.formatMemory = function () {
  var m = this.mem, i;
  m.fill(0);
  /* blank FAT16 superfloppy: 4 MiB, 512 B/sector, 1 sector/cluster */
  m[0] = 0xEB; m[1] = 0x3C; m[2] = 0x90;
  var oem = "NODMCU  ";
  for (i = 0; i < 8; i++) m[3 + i] = oem.charCodeAt(i);
  w16(m, 11, 512);         /* bytes/sector */
  m[13] = 1;               /* sectors/cluster */
  w16(m, 14, 1);           /* reserved sectors */
  m[16] = 2;               /* number of FATs */
  w16(m, 17, 512);         /* root entries */
  w16(m, 19, BLOCKS);      /* total sectors 16 */
  m[21] = 0xF8;            /* media */
  w16(m, 22, 32);          /* sectors per FAT */
  w16(m, 24, 63);          /* sectors/track */
  w16(m, 26, 255);         /* heads */
  w32(m, 28, 0);           /* hidden sectors */
  w32(m, 32, 0);           /* total sectors 32 */
  m[36] = 0x80;            /* drive number */
  m[38] = 0x29;            /* extended boot signature */
  w32(m, 39, 0x53444D4E);  /* volume serial "NMDS" */
  var label = "NODMCU SD  ", fstype = "FAT16   ";
  for (i = 0; i < 11; i++) m[43 + i] = label.charCodeAt(i);
  for (i = 0; i < 8; i++) m[54 + i] = fstype.charCodeAt(i);
  m[510] = 0x55; m[511] = 0xAA;
  /* FAT1 at sector 1 (offset 512), FAT2 at sector 33 (offset 16896) */
  for (var f = 0; f < 2; f++) {
    var fo = (1 + f * 32) * 512;
    m[fo] = 0xF8; m[fo + 1] = 0xFF; m[fo + 2] = 0xFF; m[fo + 3] = 0xFF;
  }
  /* root directory starts at sector 65: volume-label entry */
  var ro = 65 * 512;
  for (i = 0; i < 11; i++) m[ro + i] = label.charCodeAt(i);
  m[ro + 11] = 0x08;
};

SDCard.prototype.format = function () {
  this.present = true;
  this.formatMemory();
  this._resetAll();
};

SDCard.prototype.setPresent = function (on) {
  on = !!on;
  if (this.present === on) return;
  this.present = on;
  this._resetAll();
};

SDCard.prototype.loadImage = function (bytes) {
  if (!(bytes instanceof Uint8Array)) bytes = new Uint8Array(bytes || []);
  this.mem.fill(0);
  var n = Math.min(bytes.length, SIZE);
  for (var i = 0; i < n; i++) this.mem[i] = bytes[i] & 0xFF;
  this.present = true;
  this._resetAll();
};

SDCard.prototype.exportImage = function () {
  return new Uint8Array(this.mem.subarray(0, SIZE));
};

/* ---------------- pin-level interface ---------------- */
SDCard.prototype.doLine = function () {
  if (!this.present || !this.out_active) return 1;
  return (this.out_cur >> (7 - this.out_idx)) & 1;
};

SDCard.prototype.setPins = function (sel, cs, sck, mosi) {
  sel = sel ? 1 : 0; cs = cs ? 1 : 0; sck = sck ? 1 : 0; mosi = mosi ? 1 : 0;
  this.sel = sel; this.pin_cs = cs; this.pin_sck = sck; this.pin_mosi = mosi;
  if (!this.present) {
    this.prev_cs = cs; this.prev_sck = sck;
    return;
  }
  var pcs = this.prev_cs, psck = this.prev_sck;
  this.prev_cs = cs; this.prev_sck = sck;
  if (pcs === 1 && cs === 0) {
    this.outq.length = 0; this.out_active = false;
    this.in_bits = 0; this.in_byte = 0; this.cmd_buf = [];
    this.read_multi = false; this.write_multi = false; this.write_state = 0;
    this.wr_off = 0; this.wr_crc_rx = [];
  } else if (pcs === 0 && cs === 1) {
    this.outq.length = 0; this.out_active = false;
    this.in_bits = 0; this.in_byte = 0; this.cmd_buf = [];
    this.read_multi = false; this.write_multi = false; this.write_state = 0;
    this.wr_off = 0; this.wr_crc_rx = [];
  }
  if (psck === 0 && sck === 1) this._sckRise(cs, mosi);
  else if (psck === 1 && sck === 0) this._sckFall(cs);
};

SDCard.prototype._sckRise = function (cs, mosi) {
  if (!this.present) return;
  if (cs === 1) {
    if (this.pwr_clocks < 74) this.pwr_clocks++;
    return;
  }
  if (this.spi_mode && !this.initialized && this.init_started && this.init_countdown > 0)
    this.init_countdown--;
  this.in_byte = ((this.in_byte << 1) | (mosi & 1)) & 0xFF;
  this.in_bits++;
  if (this.in_bits === 8) {
    this.in_bits = 0;
    var b = this.in_byte;
    this.in_byte = 0;
    this._inputByte(b);
  }
};

SDCard.prototype._sckFall = function (cs) {
  if (!this.present || cs === 1) return;
  if (this.out_active) {
    if (this.out_idx < 7) { this.out_idx++; return; }
    this.out_active = false;
  }
  this._loadNextOut();
};

SDCard.prototype._loadNextOut = function () {
  if (this.out_active) return;
  if (!this.outq.length && this.read_multi) this._refillReadMulti();
  if (this.outq.length) {
    this.out_cur = this.outq.shift() & 0xFF;
    this.out_idx = 0;
    this.out_active = true;
  }
};

SDCard.prototype._pushOut = function (b) { this.outq.push(b & 0xFF); };
SDCard.prototype._sendR1 = function (r1) { this._pushOut(0xFF); this._pushOut(r1); };
SDCard.prototype._sendR2 = function (r1) {
  this._pushOut(0xFF); this._pushOut(r1); this._pushOut(this.idle ? 0x01 : 0x00);
};
SDCard.prototype._sendR3 = function (r1, val) {
  this._pushOut(0xFF); this._pushOut(r1);
  this._pushOut((val >>> 24) & 0xFF); this._pushOut((val >>> 16) & 0xFF);
  this._pushOut((val >>> 8) & 0xFF); this._pushOut(val & 0xFF);
};
SDCard.prototype._sendR7 = function (r1, val) { this._sendR3(r1, val); };

SDCard.prototype._queueBlock = function (addr, withR1Nid) {
  var m = this.mem, len = this.blocklen;
  if (withR1Nid) { this._pushOut(0xFF); this._pushOut(0x00); this._pushOut(0xFF); }
  this._pushOut(0xFE);
  for (var i = 0; i < len; i++) this._pushOut(m[addr + i]);
  var crc = crc16Bytes(m, addr, len);
  this._pushOut((crc >>> 8) & 0xFF); this._pushOut(crc & 0xFF);
};

SDCard.prototype._refillReadMulti = function () {
  if (!this.read_multi) return;
  var addr = this.read_next_addr;
  if (addr + this.blocklen > SIZE) { this.read_multi = false; return; }
  this._queueBlock(addr, false);
  this.read_next_addr = addr + this.blocklen;
  this.read_blocks++;
  this.last_block = addr;
  if (this.read_next_addr + this.blocklen > SIZE) this.read_multi = false;
};

/* ---------------- command log ---------------- */
SDCard.prototype._log = function (cmd, acmd, arg, r1, block, flags) {
  if (acmd) flags |= 0x01;
  if (r1 & 0x7C) flags |= 0x08;
  this.cmd_count++;
  this.last_cmd = cmd & 0x3F;
  this.last_acmd = acmd ? 1 : 0;
  this.last_arg = arg >>> 0;
  this.last_r1 = r1 & 0xFF;
  this.last_block = block >>> 0;
  var rec = { cmd: cmd & 0x3F, flags: flags & 0xFF, arg: arg >>> 0, r1: r1 & 0xFF, block: block >>> 0 };
  this.log_ring[this.log_seq % LOG_MAX] = rec;
  this.log_seq++;
  this.log_count = this.log_seq < LOG_MAX ? this.log_seq : LOG_MAX;
};

SDCard.prototype.getLogs = function (limit) {
  var n = this.log_count || 0;
  if (limit == null || limit > n) limit = n;
  var out = [], i, idx;
  for (i = 1; i <= limit; i++) {
    idx = (this.log_seq - i) % LOG_MAX;
    if (idx < 0) idx += LOG_MAX;
    out.push(this.log_ring[idx]);
  }
  return out;
};

/* ---------------- input parser ---------------- */
SDCard.prototype._inputByte = function (b) {
  if (this.write_state === 2) {
    if (this.wr_off < this.blocklen) {
      this.wr_buf[this.wr_off++] = b;
      this.wr_crc = crc16Update(this.wr_crc, b);
      return;
    }
    this.wr_crc_rx.push(b);
    if (this.wr_crc_rx.length === 2) {
      var rx = ((this.wr_crc_rx[0] << 8) | this.wr_crc_rx[1]) & 0xFFFF;
      this._finishWrite(rx);
    }
    return;
  }
  if (this.cmd_buf.length) {
    this.cmd_buf.push(b);
    if (this.cmd_buf.length === 6) {
      var buf = this.cmd_buf;
      this.cmd_buf = [];
      this._execCommand(buf);
    }
    return;
  }
  if ((b & 0xC0) === 0x40) {
    if (this.write_state === 1) { this.write_state = 0; this.write_multi = false; }
    this.cmd_buf = [b];
    return;
  }
  if (this.write_state === 1 && b === 0xFE) {
    this.write_state = 2;
    this.wr_off = 0;
    this.wr_crc = 0;
    this.wr_crc_rx = [];
  }
};

/* ---------------- write completion ---------------- */
SDCard.prototype._finishWrite = function (rxCrc) {
  this.write_state = 0;
  var crcOk = !this.crc_on || (rxCrc === this.wr_crc);
  if (!crcOk) {
    this.crc_errors++;
    this.last_data_result = 0x0B;
    this.write_multi = false;
    this._pushOut(0x0B);
    this._pushOut(0); this._pushOut(0); this._pushOut(0); this._pushOut(0);
    this.wr_crc_rx = [];
    return;
  }
  var addr = this.write_addr, len = this.blocklen, i;
  for (i = 0; i < len; i++) this.mem[addr + i] = this.wr_buf[i];
  this.write_blocks++;
  this.last_block = addr;
  this.last_data_result = 0x05;
  this._pushOut(0x05);
  this._pushOut(0); this._pushOut(0); this._pushOut(0); this._pushOut(0);
  addr += len;
  this.write_addr = addr;
  if (this.write_multi && addr + this.blocklen <= SIZE) this.write_state = 1;
  else { this.write_multi = false; this.write_state = 0; }
  this.wr_crc_rx = [];
};

/* ---------------- command executor ---------------- */
SDCard.prototype._execCommand = function (buf) {
  var idx = buf[0] & 0x3F;
  var arg = (((buf[1] << 24) | (buf[2] << 16) | (buf[3] << 8) | buf[4]) >>> 0);
  var crcByte = buf[5];
  var wasApp = this.app_cmd;
  this.app_cmd = false;
  var stopOk = (crcByte & 1) !== 0;
  var rx = (crcByte >> 1) & 0x7F;
  var crcOk = rx === crc7Bytes(buf, 5);
  var idleBit = this.idle ? 0x01 : 0x00;
  var r1, i;

  if (!this.present) return;
  if (this.pwr_clocks < 74) return;

  if (!this.spi_mode) {
    if (idx !== 0 || wasApp) return;
    if (arg !== 0 || !stopOk || !crcOk) return;
    this._resetProtocol();
    this.spi_mode = true; this.idle = true; this.pwr_clocks = 74;
    this._log(0, false, 0, 0x01, 0, 0);
    this._sendR1(0x01);
    return;
  }

  var needCrc = (idx === 0 || idx === 8 || this.crc_on);
  if (!stopOk || (needCrc && !crcOk)) {
    r1 = 0x08 | idleBit;
    this.crc_errors++;
    this._log(idx, wasApp && idx !== 55, arg, r1, 0, 0x10);
    this._sendR1(r1);
    return;
  }

  if (idx === 0) {
    if (arg !== 0) {
      r1 = 0x40 | idleBit;
      this._log(0, false, arg, r1, 0, 0);
      this._sendR1(r1);
      return;
    }
    this._resetProtocol();
    this.spi_mode = true; this.idle = true; this.pwr_clocks = 74;
    this._log(0, false, 0, 0x01, 0, 0);
    this._sendR1(0x01);
    return;
  }

  var isAcmd = wasApp && idx !== 55;
  if (idx === 55 && !isAcmd) {
    this.app_cmd = true;
    r1 = idleBit;
    this._log(55, false, arg, r1, 0, 0);
    this._sendR1(r1);
    return;
  }

  if (isAcmd) {
    if (idx === 41) {                     /* ACMD41 SD_APP_OP_COND */
      var ocrBase = 0x00FF8000;
      if (this.initialized) {
        r1 = idleBit;
        this._log(41, true, arg, r1, 0, 0);
        this._sendR3(r1, (0x80000000 | ocrBase) >>> 0);
        return;
      }
      if (!this.idle) {
        r1 = 0x05;
        this._log(41, true, arg, r1, 0, 0x20);
        this._sendR1(r1);
        return;
      }
      if (!this.init_started) {
        this.init_started = true;
        this.init_countdown = INIT_CLOCKS;
      }
      if (this.init_countdown === 0) {
        this.initialized = true; this.idle = false;
        this._log(41, true, arg, 0x00, 0, 0);
        this._sendR3(0x00, (0x80000000 | ocrBase) >>> 0);
      } else {
        this._log(41, true, arg, 0x01, 0, 0);
        this._sendR3(0x01, ocrBase);
      }
      return;
    }
    if (idx === 6) {                      /* ACMD6 SET_BUS_WIDTH (1-bit SPI) */
      if (!this.initialized) {
        r1 = 0x04 | idleBit;
        this._log(6, true, arg, r1, 0, 0x20);
        this._sendR1(r1);
        return;
      }
      if ((arg & 3) !== 0) {
        r1 = 0x40;
        this._log(6, true, arg, r1, 0, 0);
        this._sendR1(r1);
        return;
      }
      this._log(6, true, arg, 0x00, 0, 0);
      this._sendR1(0x00);
      return;
    }
    r1 = 0x04 | idleBit;
    this.illegal_count++;
    this._log(idx, true, arg, r1, 0, 0x20);
    this._sendR1(r1);
    return;
  }

  switch (idx) {
  case 8: {                               /* SEND_IF_COND */
    if (this.initialized) {
      r1 = 0x04;
      this._log(8, false, arg, r1, 0, 0x20);
      this._sendR1(r1);
      return;
    }
    if ((arg & 0x0F00) !== 0x0100) {
      r1 = 0x05;
      this._log(8, false, arg, r1, 0, 0x20);
      this._sendR1(r1);
      return;
    }
    this.if_cond_ok = true;
    this._log(8, false, arg, 0x01, 0, 0);
    this._sendR7(0x01, (0x00000100 | (arg & 0xFF)) >>> 0);
    return;
  }

  case 9:                                 /* SEND_CSD */
  case 10: {                              /* SEND_CID */
    if (!this.initialized) {
      r1 = 0x04 | idleBit;
      this._log(idx, false, arg, r1, 0, 0x20);
      this._sendR1(r1);
      return;
    }
    var reg = (idx === 9) ? CSD_BYTES : CID_BYTES;
    this._pushOut(0xFF); this._pushOut(0x00); this._pushOut(0xFF); this._pushOut(0xFE);
    for (i = 0; i < 16; i++) this._pushOut(reg[i]);
    var rcrc = crc16Bytes(reg, 0, 16);
    this._pushOut((rcrc >>> 8) & 0xFF); this._pushOut(rcrc & 0xFF);
    this._log(idx, false, arg, 0x00, 0, 0x02);
    return;
  }

  case 12: {                              /* STOP_TRANSMISSION */
    this.read_multi = false; this.write_multi = false; this.write_state = 0;
    this.outq.length = 0; this.out_active = false;
    this.wr_off = 0; this.wr_crc_rx = [];
    r1 = idleBit;
    this._pushOut(0xFF); this._pushOut(0xFF); this._pushOut(r1);
    this._log(12, false, arg, r1, 0, 0);
    return;
  }

  case 13:                                /* SEND_STATUS */
    r1 = idleBit;
    this._log(13, false, arg, r1, 0, 0);
    this._sendR2(r1);
    return;

  case 16: {                              /* SET_BLOCKLEN */
    if (!this.initialized) {
      r1 = 0x04 | idleBit;
      this._log(16, false, arg, r1, 0, 0x20);
      this._sendR1(r1);
      return;
    }
    if (arg < 1 || arg > 512) {
      r1 = 0x40;
      this._log(16, false, arg, r1, 0, 0);
      this._sendR1(r1);
      return;
    }
    this.blocklen = arg >>> 0;
    this._log(16, false, arg, 0x00, 0, 0);
    this._sendR1(0x00);
    return;
  }

  case 17:                                /* READ_SINGLE_BLOCK */
  case 18: {                              /* READ_MULTIPLE_BLOCK */
    if (!this.initialized) {
      r1 = 0x04 | idleBit;
      this._log(idx, false, arg, r1, 0, 0x22);
      this._sendR1(r1);
      return;
    }
    if (arg > SIZE - this.blocklen) {
      r1 = 0x20;
      this._log(idx, false, arg, r1, 0, 0x22);
      this._sendR1(r1);
      return;
    }
    this.last_block = arg;
    this.read_blocks++;
    if (idx === 17) {
      this.read_multi = false;
      this._queueBlock(arg, true);
      this._log(17, false, arg, 0x00, arg, 0x02);
    } else {
      this.read_multi = true;
      this.read_next_addr = arg + this.blocklen;
      this._queueBlock(arg, true);
      if (this.read_next_addr + this.blocklen > SIZE) this.read_multi = false;
      this._log(18, false, arg, 0x00, arg, 0x42);
    }
    return;
  }

  case 24:                                /* WRITE_BLOCK */
  case 25: {                              /* WRITE_MULTIPLE_BLOCK */
    if (!this.initialized) {
      r1 = 0x04 | idleBit;
      this._log(idx, false, arg, r1, 0, 0x24);
      this._sendR1(r1);
      return;
    }
    if (arg > SIZE - this.blocklen) {
      r1 = 0x20;
      this._log(idx, false, arg, r1, 0, 0x24);
      this._sendR1(r1);
      return;
    }
    this.last_block = arg;
    this.write_addr = arg;
    this.write_multi = (idx === 25);
    this.write_state = 1;
    this.wr_off = 0; this.wr_crc = 0; this.wr_crc_rx = [];
    this._log(idx, false, arg, 0x00, arg, idx === 25 ? 0x44 : 0x04);
    this._sendR1(0x00);
    return;
  }

  case 32:                                /* ERASE_WR_BLK_START */
  case 33: {                              /* ERASE_WR_BLK_END */
    if (!this.initialized) {
      r1 = 0x04 | idleBit;
      this._log(idx, false, arg, r1, 0, 0x20);
      this._sendR1(r1);
      return;
    }
    if (arg >= SIZE) {
      r1 = 0x20;
      this._log(idx, false, arg, r1, 0, 0x20);
      this._sendR1(r1);
      return;
    }
    if (idx === 32) this.erase_start = arg; else this.erase_end = arg;
    this._log(idx, false, arg, 0x00, arg, 0);
    this._sendR1(0x00);
    return;
  }

  case 38: {                              /* ERASE */
    if (!this.initialized) {
      r1 = 0x04 | idleBit;
      this._log(38, false, arg, r1, 0, 0x20);
      this._sendR1(r1);
      return;
    }
    if (this.erase_start < 0 || this.erase_end < 0 || this.erase_start > this.erase_end) {
      r1 = 0x40;
      this._log(38, false, arg, r1, 0, 0);
      this._sendR1(r1);
      return;
    }
    for (var ea = this.erase_start; ea <= this.erase_end; ea++) this.mem[ea] = 0;
    this.erase_count++;
    this.erase_start = -1; this.erase_end = -1;
    this._log(38, false, arg, 0x00, 0, 0);
    this._sendR1(0x00);
    return;
  }

  case 58: {                              /* READ_OCR */
    var ocr = (0x00FF8000 | (this.initialized ? 0x80000000 : 0)) >>> 0;
    r1 = idleBit;
    this._log(58, false, arg, r1, 0, 0);
    this._sendR3(r1, ocr);
    return;
  }

  case 59:                                /* CRC_ON_OFF */
    this.crc_on = (arg & 1) !== 0;
    r1 = idleBit;
    this._log(59, false, arg, r1, 0, 0);
    this._sendR1(r1);
    return;

  default:
    r1 = 0x04 | idleBit;
    this.illegal_count++;
    this._log(idx, false, arg, r1, 0, 0x20);
    this._sendR1(r1);
    return;
  }
};

/* ---------------- info/status ---------------- */
SDCard.prototype.info = function () {
  return {
    present: this.present ? 1 : 0,
    spi_mode: this.spi_mode ? 1 : 0,
    idle: this.idle ? 1 : 0,
    initialized: this.initialized ? 1 : 0,
    crc_on: this.crc_on ? 1 : 0,
    blocklen: this.blocklen >>> 0,
    size: SIZE,
    blocks: BLOCKS,
    pwr_clocks: this.pwr_clocks >>> 0,
    init_countdown: this.init_countdown >>> 0,
    read_multi: this.read_multi ? 1 : 0,
    write_multi: this.write_multi ? 1 : 0,
    write_state: this.write_state >>> 0,
    sel: this.sel ? 1 : 0,
    cs: this.pin_cs ? 1 : 0,
    sck: this.pin_sck ? 1 : 0,
    mosi: this.pin_mosi ? 1 : 0,
    miso: (this.sel ? this.doLine() : 0) ? 1 : 0,
    contention: this.contention ? 1 : 0,
    cmd_count: this.cmd_count >>> 0,
    read_blocks: this.read_blocks >>> 0,
    write_blocks: this.write_blocks >>> 0,
    erase_count: this.erase_count >>> 0,
    crc_errors: this.crc_errors >>> 0,
    illegal_count: this.illegal_count >>> 0,
    last_cmd: this.last_cmd >>> 0,
    last_acmd: this.last_acmd >>> 0,
    last_arg: this.last_arg >>> 0,
    last_r1: this.last_r1 >>> 0,
    last_block: this.last_block >>> 0,
    last_data_result: this.last_data_result >>> 0,
    erase_start: this.erase_start >= 0 ? this.erase_start >>> 0 : 0xFFFFFFFF,
    erase_end: this.erase_end >= 0 ? this.erase_end >>> 0 : 0xFFFFFFFF,
    log_seq: this.log_seq >>> 0,
    log_count: this.log_count >>> 0
  };
};

root.SDCard = SDCard;
if (typeof module !== "undefined" && module.exports) module.exports = { SDCard: SDCard };
})(typeof window !== "undefined" ? window : (typeof globalThis !== "undefined" ? globalThis : this));
