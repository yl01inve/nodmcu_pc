/* Xtensa LX106 CPU interpreter (ESP8266). Strict, register-level.
   Executes real 24-bit/16-bit machine code. No high-level shortcuts. */
(function (root) {
"use strict";
function se(v, bits) { var m = 1 << (bits - 1); return (v ^ m) - m; }
/* BEQI/BNEI/BLTI/BGEI/BLTUI/BGEUI 4-bit immediate decode (field -> value) */
var IMM4 = [-1, 1, 2, 3, 4, 5, 6, 7, 8, 10, 12, 16, 32, 64, 128, 256];

function CPU(bus) {
  this.bus = bus;
  this.a = new Int32Array(16);      // AR0..AR15
  this.pc = 0;
  this.sar = 0;                     // shift-amount register (0..32)
  this.cycles = 0;
  this.halted = false;
  this.trap = null;                 // message when illegal/abort
  this.trace = null;                // optional cb(pc,word,op0)
  /* interrupts: PS(0xE6) INTENABLE(0xE4) VECBASE(0xE7) EPC1(0xB1) EXCCAUSE(0xE8) */
  this.ps = 0; this.intenable = 0; this.vecbase = 0x40000000 >>> 0;
  this.epc1 = 0; this.eps1 = 0; this.exccause = 0; this.irqPending = false;
}
var P = CPU.prototype;

P.reset = function (pc) {
  for (var i = 0; i < 16; i++) this.a[i] = 0;
  this.pc = pc >>> 0;
  this.sar = 0; this.cycles = 0; this.halted = false; this.trap = null;
  this.ps = 0; this.intenable = 0; this.vecbase = 0x40000000 >>> 0;
  this.epc1 = 0; this.eps1 = 0; this.exccause = 0; this.irqPending = false;
};

P.step = function () {
  /* level-1 interrupt check (taken between instructions, like real hardware) */
  if (!this.halted && this.irqPending && (this.intenable & 1) &&
      (this.ps & 0xF) === 0 && !(this.ps & 0x10)) {
    this.eps1 = this.ps; this.epc1 = this.pc >>> 0;
    this.ps = (this.ps & ~0xF) | 1; this.ps |= 0x10;   // INTLEVEL=1, EXCM=1
    this.pc = (this.vecbase + 0x10) >>> 0;             // level-1 vector
    return;
  }
  var bus = this.bus, a = this.a;
  var pc = this.pc >>> 0;
  var b0, w, len, m, o;
  if (pc >= 0x40100000 && pc < 0x40110000) {           /* IRAM fast path */
    m = bus.iram; o = pc - 0x40100000; b0 = m[o];
    if ((b0 & 0xF) >= 8) { w = (b0 | (m[o + 1] << 8)) >>> 0; len = 2; }
    else { w = (b0 | (m[o + 1] << 8) | (m[o + 2] << 16)) >>> 0; len = 3; }
  } else if (pc >= 0x40200000 && pc < 0x40300000) {     /* flash fast path */
    m = bus.flash; o = pc - 0x40200000; b0 = m[o];
    if ((b0 & 0xF) >= 8) { w = (b0 | (m[o + 1] << 8)) >>> 0; len = 2; }
    else { w = (b0 | (m[o + 1] << 8) | (m[o + 2] << 16)) >>> 0; len = 3; }
  } else {
    b0 = bus.rd8(pc);
    if ((b0 & 0xF) >= 8) { w = (b0 | (bus.rd8(pc + 1) << 8)) >>> 0; len = 2; }
    else { w = (b0 | (bus.rd8(pc + 1) << 8) | (bus.rd8(pc + 2) << 16)) >>> 0; len = 3; }
  }
  var next = (pc + len) >>> 0;
  if (this.trace) this.trace(pc, w, len);
  this.pc = next;
  this.cycles++;
  if ((w & 0xF) >= 8) return this._narrow(w, pc, next, len);
  return this._wide(w, pc, next, len);
};

P._wide = function (w, pc, next, len) {
  var a = this.a, bus = this.bus;
  var op0 = w & 0xF, t = (w >> 4) & 0xF, s = (w >> 8) & 0xF, r = (w >> 12) & 0xF,
      op1 = (w >> 16) & 0xF, op2 = (w >> 20) & 0xF;
  switch (op0) {
    case 0x0:
      if (op1 === 0 && op2 === 0) {
        /* system / callx / ret */
        if (r === 0 && t === 0xC) { a[0] = pc + 3; this.pc = a[s] >>> 0; return; } // CALLX0
        if (r === 0 && t === 0x8) { this.pc = a[s] >>> 0; return; }                 // RET
        if (r === 0 && t === 0xa) { this.pc = a[s] >>> 0; return; }                 // JX
        if (r === 2 && (t === 0xC || t === 0x0 || t === 0x1)) return;                // MEMW/ISYNC/RSYNC
        if (r === 3 && t === 0x1) { this.pc = this.epc1 >>> 0; this.ps = this.eps1; return; } // RFI
        if (r === 0 && t === 0x0) { a[0] = pc + 3; this.pc = a[s] >>> 0; return; }   // CALLX0 alias
        return this._trap("system r=" + r + " t=" + t, w, pc);
      }
      if (op1 === 0 && op2 === 6) { a[r] = (s === 1) ? (a[t] < 0 ? -a[t] : a[t]) : (-a[t] | 0); return; } // ABS/NEG
      if (op1 === 1) {   /* shifts + 16-bit mul */
        switch (op2) {
          case 0: case 1: { var sh = (32 - (((op2 << 4) | t) & 0x1F)) & 0x1F; a[r] = (a[s] << sh) | 0; return; } // SLLI
          case 2: case 3: { var sh = ((op2 & 1) << 4) | s; a[r] = (a[t] >> sh) | 0; return; }   // SRAI (src=t)
          case 4: case 5: { var sh = ((op2 & 1) << 4) | s; a[r] = (a[t] >>> sh) | 0; return; }  // SRLI (src=t)
          case 8: { var s8 = this.sar; if (s8 === 0) a[r] = a[t]; else a[r] = ((a[t] >>> s8) | (a[s] << (32 - s8))) | 0; return; } // SRC
          case 9: a[r] = (this.sar >= 32) ? 0 : ((a[t] >>> this.sar) | 0); return; // SRL
          case 0xA: a[r] = (this.sar >= 32) ? 0 : ((a[s] << this.sar) | 0); return; // SLL
          case 0xB: a[r] = (this.sar >= 32) ? (a[t] < 0 ? -1 : 0) : ((a[t] >> this.sar) | 0); return; // SRA
          case 0xC: a[r] = ((a[s] & 0xFFFF) * (a[t] & 0xFFFF)) | 0; return; // MUL16U
          case 0xD: a[r] = ((a[s] << 16 >> 16) * (a[t] << 16 >> 16)) | 0; return; // MUL16S
        }
        return this._trap("op0=0 op1=1 op2=" + op2, w, pc);
      }
      switch (op1) {
        case 0:
          switch (op2) {
            case 1: a[r] = a[s] & a[t]; return;
            case 2: a[r] = a[s] | a[t]; return;
            case 3: a[r] = a[s] ^ a[t]; return;
            case 8: a[r] = (a[s] + a[t]) | 0; return;
            case 9: a[r] = ((a[s] << 1) + a[t]) | 0; return;   // ADDX2
            case 0xA: a[r] = ((a[s] << 2) + a[t]) | 0; return;  // ADDX4
            case 0xB: a[r] = ((a[s] << 3) + a[t]) | 0; return;  // ADDX8
            case 0xC: a[r] = (a[s] - a[t]) | 0; return;
            case 0xD: a[r] = ((a[s] << 1) - a[t]) | 0; return;  // SUBX2
            case 0xE: a[r] = ((a[s] << 2) - a[t]) | 0; return;  // SUBX4
            case 0xF: a[r] = ((a[s] << 3) - a[t]) | 0; return;  // SUBX8
            case 4: /* SAR set: r=0 SSR, r=1 SSL, r=2 SSA8L, r=3 SSA8B */
              if (r === 0 || r === 1) this.sar = a[s] & 0x1F;   // SSR / SSL
              else if (r === 2) this.sar = (a[s] & 3) << 3;     // SSA8L
              else this.sar = (4 - (a[s] & 3)) << 3;            // SSA8B
              return;
          }
          break;
        case 2: /* 32-bit mul */
          switch (op2) {
            case 8: a[r] = Math.imul(a[s], a[t]); return;
            case 0xA: a[r] = Math.imul(a[s] >>> 0, a[t] >>> 0); return;
            case 0xB: a[r] = Math.imul(a[s], a[t]) | 0; return;
          }
          break;
        case 3: /* min/max/movcc + RSR/WSR special registers */
          if (op2 === 0) { var sr0 = (r << 4) | s; /* RSR: sr=(r<<4)|s */
            var v0 = (sr0 === 234) ? this.cycles : (sr0 === 3) ? this.sar :
                     (sr0 === 230) ? this.ps : (sr0 === 231) ? this.vecbase :
                     (sr0 === 228) ? this.intenable : (sr0 === 226) ? (this.irqPending ? 1 : 0) :
                     (sr0 === 177) ? this.epc1 : (sr0 === 232) ? this.exccause : 0;
            a[t] = v0 | 0; return; }
          if (op2 === 1) { var sr1 = (r << 4) | s; /* WSR */
            if (sr1 === 3) this.sar = a[t] & 0x1F;
            else if (sr1 === 234) this.cycles = a[t] >>> 0;
            else if (sr1 === 230) this.ps = a[t] >>> 0;
            else if (sr1 === 231) this.vecbase = a[t] >>> 0;
            else if (sr1 === 228) this.intenable = a[t] >>> 0;
            else if (sr1 === 177) this.epc1 = a[t] >>> 0;
            return; }
          switch (op2) {
            case 4: a[r] = a[s] < a[t] ? a[s] : a[t]; return;
            case 5: a[r] = a[s] > a[t] ? a[s] : a[t]; return;
            case 8: if (a[t] === 0) a[r] = a[s]; return;   // MOVEQZ
            case 9: if (a[t] !== 0) a[r] = a[s]; return;   // MOVNEZ
            case 0xA: if (a[t] < 0) a[r] = a[s]; return;   // MOVLTZ
            case 0xB: if (a[t] >= 0) a[r] = a[s]; return;  // MOVGEZ
          }
          break;
        case 4: case 5: { /* EXTUI: width=(op2)+1 bits, shift=s|((op1&1)<<4), src=t, dest=r */
          var sh = s | ((op1 & 1) << 4);
          var width = op2 + 1; var mask = (width >= 32) ? 0xFFFFFFFF : ((1 << width) >>> 0) - 1;
          a[r] = ((a[t] >>> sh) & mask) | 0; return;
        }
      }
      return this._trap("op0=0 op1=" + op1 + " op2=" + op2, w, pc);

    case 0x1: { /* L32R */
      var off = (w >> 8) & 0xFFFF;
      var base = (pc + 3) & ~3;
      var target = (base + (se(off, 16) << 2)) >>> 0;
      a[t] = bus.rd32(target) | 0; return;
    }

    case 0x2: { /* RRI8 */
      var sub = (w >> 12) & 0xF, imm = (w >> 16) & 0xFF, ims = se(imm, 8);
      switch (sub) {
        case 0x0: a[t] = bus.rd8((a[s] + imm) >>> 0); return;                       // L8UI
        case 0x1: a[t] = bus.rd16((a[s] + (imm << 1)) >>> 0); return;              // L16UI
        case 0x9: a[t] = se(bus.rd16((a[s] + (imm << 1)) >>> 0), 16); return;      // L16SI
        case 0x2: a[t] = bus.rd32((a[s] + (imm << 2)) >>> 0) | 0; return;          // L32I
        case 0x4: bus.wr8((a[s] + imm) >>> 0, a[t]); return;                       // S8I
        case 0x5: bus.wr16((a[s] + (imm << 1)) >>> 0, a[t]); return;               // S16I
        case 0x6: bus.wr32((a[s] + (imm << 2)) >>> 0, a[t]); return;               // S32I
        case 0xA: { var imm12 = ((w >> 8) & 0xF) << 8 | imm; a[t] = se(imm12, 12); return; } // MOVI
        case 0xC: a[t] = (a[s] + ims) | 0; return;                                  // ADDI
        case 0xD: a[t] = (a[s] + (ims << 8)) | 0; return;                           // ADDMI
      }
      return this._trap("RRI8 sub=" + sub, w, pc);
    }

    case 0x5: { /* CALL0 */
      var o = se((w >> 6) & 0x3FFFF, 18);
      var b = (pc + 4) & ~3;
      a[0] = pc + 3;
      this.pc = (b + (o << 2)) >>> 0; return;
    }

    case 0x6: { /* J / compare / immediate branches */
      if ((t & 3) === 0) { /* J: 18-bit offset at bits[23:6], rel to pc+4 */
        var jo = se((w >> 6) & 0x3FFFF, 18);
        this.pc = (pc + 4 + jo) >>> 0; return;
      }
      var cc = t, fam = cc & 3;
      if (fam === 1) { /* single-register compare (12-bit offset at [23:12]) */
        var roff = se((w >> 12) & 0xFFF, 12);
        var rtarget = (pc + 4 + roff) >>> 0;
        var reg = a[s] | 0;
        var take = (cc === 1) ? (reg === 0) : (cc === 5) ? (reg !== 0) :
                   (cc === 9) ? (reg < 0) : (reg >= 0);   // 1 BEQZ,5 BNEZ,9 BLTZ,D BGEZ
        if (take) this.pc = rtarget; return;
      } else { /* immediate compare (8-bit offset at [23:16], imm4=[15:12]) */
        var imm4 = IMM4[(w >> 12) & 0xF], off8 = se((w >> 16) & 0xFF, 8);
        var itarget = (pc + 4 + off8) >>> 0;
        var sv = a[s] | 0, uv = a[s] >>> 0, take2;
        if (fam === 2) {   /* signed: beqi(2) bnei(6) blti(a) bgei(e) */
          switch (cc) { case 2: take2 = (sv === imm4); break;
                        case 6: take2 = (sv !== imm4); break;
                        case 0xA: take2 = (sv < imm4); break;
                        default: take2 = (sv >= imm4); }
        } else {           /* unsigned: bltui(b) bgeui(f) */
          switch (cc) { case 0xB: take2 = (uv < (imm4 >>> 0)); break;
                        default: take2 = (uv >= (imm4 >>> 0)); }
        }
        if (take2) this.pc = itarget; return;
      }
    }

    case 0x7: { /* register / bit branches */
      var cond = r;
      var off = se((w >> 16) & 0xFF, 8);
      var tgt = (pc + 4 + off) >>> 0;
      switch (cond) {
        case 1: if ((a[s] | 0) === (a[t] | 0)) this.pc = tgt; return;   // BEQ
        case 9: if ((a[s] | 0) !== (a[t] | 0)) this.pc = tgt; return;   // BNE
        case 2: if ((a[s] | 0) < (a[t] | 0)) this.pc = tgt; return;     // BLT
        case 0xA: if ((a[s] | 0) >= (a[t] | 0)) this.pc = tgt; return;  // BGE
        case 3: if ((a[s] >>> 0) < (a[t] >>> 0)) this.pc = tgt; return; // BLTU
        case 0xB: if ((a[s] >>> 0) >= (a[t] >>> 0)) this.pc = tgt; return;// BGEU
        case 6: if (((a[s] >>> t) & 1) === 0) this.pc = tgt; return;    // BBCI (bit=t)
        case 0xE: if (((a[s] >>> t) & 1) === 1) this.pc = tgt; return;  // BBSI (bit=t)
        case 0: if (((a[s] & a[t]) | 0) === 0) this.pc = tgt; return;   // BNONE
        case 8: if (((a[s] & a[t]) | 0) !== 0) this.pc = tgt; return;   // BANY
        case 4: if (((a[s] & a[t]) | 0) === (a[t] | 0)) this.pc = tgt; return; // BALL
        case 0xC: if (((a[s] & a[t]) | 0) !== (a[t] | 0)) this.pc = tgt; return; // BNALL
        case 5: if (((a[s] >>> (a[t] & 31)) & 1) === 0) this.pc = tgt; return; // BBC
        case 0xD: if (((a[s] >>> (a[t] & 31)) & 1) === 1) this.pc = tgt; return; // BBS
      }
      return this._trap("branch cond=" + cond, w, pc);
    }
  }
  return this._trap("op0=" + op0, w, pc);
};

P._narrow = function (w, pc, next, len) {
  var a = this.a, bus = this.bus;
  var op0 = w & 0xF, t = (w >> 4) & 0xF, s = (w >> 8) & 0xF, r = (w >> 12) & 0xF;
  switch (op0) {
    case 0x8: a[t] = bus.rd32((a[s] + (((w >> 12) & 0xF) << 2)) >>> 0) | 0; return; // L32I.N
    case 0x9: bus.wr32((a[s] + (((w >> 12) & 0xF) << 2)) >>> 0, a[t]); return;      // S32I.N
    case 0xA: a[r] = (a[s] + a[t]) | 0; return;                                     // ADD.N
    case 0xB: { var ni = (t === 0) ? -1 : t; a[r] = (a[s] + ni) | 0; return; } // ADDI.N (0=>-1, 1..15=>+imm)
    case 0xC:
      if (t & 8) { /* BEQZ.N (t in 8..b) / BNEZ.N (t in c..f) */
        var off6 = ((t & 3) << 4) | r;                // 6-bit unsigned (forward) offset
        var tgt = (pc + 4 + off6) >>> 0;
        var take = (t & 4) ? ((a[s] | 0) !== 0) : ((a[s] | 0) === 0);
        if (take) this.pc = tgt; return;
      }
      { var imm7 = (((w >> 4) & 0xF) << 4) | ((w >> 12) & 0xF); a[s] = (imm7 >= 96) ? (imm7 - 128) : imm7; return; } // MOVI.N (-32..95)
    case 0xD:
      if (w === 0xF00D) { this.pc = a[0] >>> 0; return; }        // RET.N
      if (w === 0xF03D) return;                                   // NOP.N
      a[t] = a[s]; return;                                        // MOV.N
  }
  return this._trap("narrow op0=" + op0, w, pc);
};

P._trap = function (msg, w, pc) {
  this.halted = true;
  this.trap = "Illegal/unsupported @0x" + pc.toString(16) + ": " + msg +
              " (word=0x" + w.toString(16) + ")";
};

P.run = function (maxCycles) {
  while (!this.halted && this.cycles < maxCycles) this.step();
  return this.cycles;
};

root.Xtensa = CPU;
root.se = se;
})(typeof module !== "undefined" ? module.exports : (window.ESP = window.ESP || {}));
