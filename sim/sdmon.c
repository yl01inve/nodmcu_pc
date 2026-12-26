#include "sdmon.h"

#define SIZE (4u * 1024u * 1024u)
#define BLOCKS (SIZE / 512u)
#define INIT_CLOCKS 2048u
#define LOG_MAX 16u

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef int32_t i32;

static u8 mem[SIZE];
static u8 wr_buf[512];
static u32 wr_off, wr_crc;
static u8 wr_crc_rx[2];
static u32 wr_crc_n;

static int present;
static int contention;
static int sel;
static int pin_cs, pin_sck, pin_mosi;
static int prev_cs, prev_sck;

static int spi_mode, idle, initialized;
static u32 pwr_clocks, init_countdown;
static int init_started, app_cmd, crc_on;
static u32 blocklen;
static int read_multi, write_multi;
static u32 read_next_addr, write_addr;
static int write_state;
static u32 erase_start, erase_end;
static int in_bits;
static u32 in_byte;
static u8 cmd_buf[6];
static int cmd_len;
static u8 outq[2048];
static u32 out_head, out_tail, out_count;
static u8 out_cur;
static int out_idx, out_active;
static int if_cond_ok;
static u32 last_cmd, last_acmd, last_arg, last_r1, last_block, last_data_result;
static u32 cmd_count, read_blocks, write_blocks, erase_count, crc_errors, illegal_count;

typedef struct { u32 cmd, flags, arg, r1, block; } sd_log;
static sd_log log_ring[LOG_MAX];
static u8 log_buf[LOG_MAX * sizeof(sd_log)];
static u32 log_seq, log_count, log_out_n;

static u8 CID_BYTES[16], CSD_BYTES[16];

static u8 crc7_buf(const u8 *b, int n) {
  u32 crc = 0; int i, j;
  for (i = 0; i < n; i++) {
    for (j = 7; j >= 0; j--) {
      u32 bit = ((b[i] >> j) & 1u) ^ ((crc >> 6) & 1u);
      crc = (crc << 1) & 0x7Fu;
      if (bit) crc ^= 0x09u;
    }
  }
  return (u8)(crc & 0x7Fu);
}
static u32 crc16_byte(u32 crc, u8 b) {
  int i;
  crc = (crc ^ ((u32)b << 8)) & 0xFFFFu;
  for (i = 0; i < 8; i++)
    crc = (crc & 0x8000u) ? (((crc << 1) ^ 0x1021u) & 0xFFFFu) : ((crc << 1) & 0xFFFFu);
  return crc & 0xFFFFu;
}
static u16 crc16_buf(const u8 *b, u32 n) {
  u32 c = 0; u32 i;
  for (i = 0; i < n; i++) c = crc16_byte(c, b[i]);
  return (u16)c;
}
static void put_bits(u8 *bits, int hi, int lo, u32 val) {
  int p;
  for (p = lo; p <= hi; p++)
    if ((val >> (p - lo)) & 1u) bits[127 - p] = 1;
}
static void bits_to_bytes(const u8 *bits, u8 *out) {
  int i, j;
  for (i = 0; i < 16; i++) {
    u32 v = 0;
    for (j = 0; j < 8; j++) v = (v << 1) | bits[i * 8 + j];
    out[i] = (u8)v;
  }
}
static void build_cid(void) {
  u8 bits[128]; int i; u8 name[5] = {0x53,0x44,0x45,0x4D,0x55};
  for (i = 0; i < 128; i++) bits[i] = 0;
  put_bits(bits, 127, 120, 0x03);
  put_bits(bits, 119, 104, 0x5344);
  for (i = 0; i < 5; i++) put_bits(bits, 103 - i * 8, 96 - i * 8, name[i]);
  put_bits(bits, 63, 56, 0x10);
  put_bits(bits, 55, 24, 0x4E4F444D);
  put_bits(bits, 19, 8, (12u << 8) | 26u);
  bits_to_bytes(bits, CID_BYTES);
  CID_BYTES[15] = (u8)((crc7_buf(CID_BYTES, 15) << 1) | 1u);
}
static void build_csd(void) {
  u8 bits[128]; int i;
  for (i = 0; i < 128; i++) bits[i] = 0;
  put_bits(bits, 127, 126, 0);
  put_bits(bits, 119, 112, 0x0E);
  put_bits(bits, 111, 104, 0x00);
  put_bits(bits, 103, 96, 0x32);
  put_bits(bits, 95, 84, 0x5B5);
  put_bits(bits, 83, 80, 9);
  put_bits(bits, 79, 79, 1);
  put_bits(bits, 78, 78, 1);
  put_bits(bits, 77, 77, 1);
  put_bits(bits, 76, 76, 0);
  put_bits(bits, 73, 62, 2047);
  put_bits(bits, 61, 59, 3);
  put_bits(bits, 58, 56, 4);
  put_bits(bits, 55, 53, 3);
  put_bits(bits, 52, 50, 4);
  put_bits(bits, 49, 47, 0);
  put_bits(bits, 46, 46, 1);
  put_bits(bits, 45, 39, 0x7F);
  put_bits(bits, 38, 32, 0);
  put_bits(bits, 31, 31, 0);
  put_bits(bits, 28, 26, 2);
  put_bits(bits, 25, 22, 9);
  put_bits(bits, 21, 21, 1);
  put_bits(bits, 15, 15, 0);
  put_bits(bits, 14, 14, 0);
  put_bits(bits, 13, 13, 0);
  put_bits(bits, 12, 12, 0);
  put_bits(bits, 11, 10, 0);
  bits_to_bytes(bits, CSD_BYTES);
  CSD_BYTES[15] = (u8)((crc7_buf(CSD_BYTES, 15) << 1) | 1u);
}

static void w16(u8 *m, u32 o, u32 v) { m[o] = (u8)v; m[o + 1] = (u8)(v >> 8); }
static void w32(u8 *m, u32 o, u32 v) {
  m[o] = (u8)v; m[o + 1] = (u8)(v >> 8); m[o + 2] = (u8)(v >> 16); m[o + 3] = (u8)(v >> 24);
}
static void format_memory(void) {
  u32 i, f, fo;
  const char *oem = "NODMCU  ", *label = "NODMCU SD  ", *fstype = "FAT16   ";
  for (i = 0; i < SIZE; i++) mem[i] = 0;
  mem[0] = 0xEB; mem[1] = 0x3C; mem[2] = 0x90;
  for (i = 0; i < 8; i++) mem[3 + i] = (u8)oem[i];
  w16(mem, 11, 512);
  mem[13] = 1;
  w16(mem, 14, 1);
  mem[16] = 2;
  w16(mem, 17, 512);
  w16(mem, 19, BLOCKS);
  mem[21] = 0xF8;
  w16(mem, 22, 32);
  w16(mem, 24, 63);
  w16(mem, 26, 255);
  w32(mem, 28, 0);
  w32(mem, 32, 0);
  mem[36] = 0x80;
  mem[38] = 0x29;
  w32(mem, 39, 0x53444D4Eu);
  for (i = 0; i < 11; i++) mem[43 + i] = (u8)label[i];
  for (i = 0; i < 8; i++) mem[54 + i] = (u8)fstype[i];
  mem[510] = 0x55; mem[511] = 0xAA;
  for (f = 0; f < 2; f++) {
    fo = (1 + f * 32) * 512;
    mem[fo] = 0xF8; mem[fo + 1] = 0xFF; mem[fo + 2] = 0xFF; mem[fo + 3] = 0xFF;
  }
  fo = 65 * 512;
  for (i = 0; i < 11; i++) mem[fo + i] = (u8)label[i];
  mem[fo + 11] = 0x08;
}

static void outq_clear(void) { out_head = out_tail = out_count = 0; }
static void push_out(u8 b) {
  if (out_count >= sizeof(outq)) return;
  outq[out_tail] = b;
  out_tail = (out_tail + 1) & (sizeof(outq) - 1);
  out_count++;
}
static u8 pop_out(void) {
  u8 b = outq[out_head];
  out_head = (out_head + 1) & (sizeof(outq) - 1);
  out_count--;
  return b;
}

static void reset_protocol(void) {
  spi_mode = 0; idle = 0; initialized = 0;
  pwr_clocks = 0; init_started = 0; init_countdown = 0;
  app_cmd = 0; crc_on = 0; blocklen = 512;
  read_multi = 0; read_next_addr = 0;
  write_multi = 0; write_state = 0; write_addr = 0;
  wr_off = 0; wr_crc = 0; wr_crc_n = 0;
  erase_start = 0xFFFFFFFFu; erase_end = 0xFFFFFFFFu;
  in_bits = 0; in_byte = 0; cmd_len = 0;
  outq_clear(); out_active = 0; out_cur = 0; out_idx = 0;
  if_cond_ok = 0;
  last_cmd = 0; last_acmd = 0; last_arg = 0; last_r1 = 0; last_block = 0; last_data_result = 0;
}
static void clear_stats(void) {
  cmd_count = 0; read_blocks = 0; write_blocks = 0; erase_count = 0;
  crc_errors = 0; illegal_count = 0;
}
static void reset_all(void) {
  u32 i;
  reset_protocol();
  clear_stats();
  log_seq = 0; log_count = 0;
  contention = 0;
  prev_cs = 1; prev_sck = 0;
  pin_cs = 1; pin_sck = 0; pin_mosi = 1;
  for (i = 0; i < LOG_MAX; i++) {
    log_ring[i].cmd = 0; log_ring[i].flags = 0; log_ring[i].arg = 0;
    log_ring[i].r1 = 0; log_ring[i].block = 0;
  }
}
void sdmon_init(void) {
  build_cid(); build_csd();
  present = 1;
  sdmon_format();
}
void sdmon_power_cycle(void) { reset_all(); }
void sdmon_format(void) {
  present = 1;
  format_memory();
  reset_all();
}
void sdmon_set_present(int on) {
  on = on ? 1 : 0;
  if (present == on) return;
  present = on;
  reset_all();
}
void sdmon_load_done(void) { present = 1; reset_all(); }
u8 *sdmon_mem(void) { return mem; }
u32 sdmon_size(void) { return SIZE; }

static void log_cmd(u32 cmd, int acmd, u32 arg, u32 r1, u32 block, u32 flags) {
  u32 idx;
  sd_log *rec;
  if (acmd) flags |= 0x01u;
  if (r1 & 0x7Cu) flags |= 0x08u;
  cmd_count++;
  last_cmd = cmd & 0x3Fu;
  last_acmd = acmd ? 1u : 0u;
  last_arg = arg;
  last_r1 = r1 & 0xFFu;
  last_block = block;
  idx = log_seq & (LOG_MAX - 1u);
  rec = &log_ring[idx];
  rec->cmd = cmd & 0x3Fu;
  rec->flags = flags & 0xFFu;
  rec->arg = arg;
  rec->r1 = r1 & 0xFFu;
  rec->block = block;
  log_seq++;
  log_count = log_seq < LOG_MAX ? log_seq : LOG_MAX;
}

static void queue_block(u32 addr, int with_r1_nid) {
  u32 i, len = blocklen;
  u16 crc;
  if (with_r1_nid) { push_out(0xFF); push_out(0x00); push_out(0xFF); }
  push_out(0xFE);
  for (i = 0; i < len; i++) push_out(mem[addr + i]);
  crc = crc16_buf(&mem[addr], len);
  push_out((u8)(crc >> 8)); push_out((u8)crc);
}
static void refill_read_multi(void) {
  u32 addr;
  if (!read_multi) return;
  addr = read_next_addr;
  if (addr + blocklen > SIZE) { read_multi = 0; return; }
  queue_block(addr, 0);
  read_next_addr = addr + blocklen;
  read_blocks++;
  last_block = addr;
  if (read_next_addr + blocklen > SIZE) read_multi = 0;
}
static void load_next_out(void) {
  if (out_active) return;
  if (!out_count && read_multi) refill_read_multi();
  if (out_count) {
    out_cur = pop_out();
    out_idx = 0;
    out_active = 1;
  }
}
static void finish_write(u32 rxCrc) {
  int crcOk;
  u32 addr, i, len;
  write_state = 0;
  crcOk = !crc_on || (rxCrc == (wr_crc & 0xFFFFu));
  if (!crcOk) {
    crc_errors++;
    last_data_result = 0x0B;
    write_multi = 0;
    push_out(0x0B);
    push_out(0); push_out(0); push_out(0); push_out(0);
    wr_crc_n = 0;
    return;
  }
  addr = write_addr; len = blocklen;
  for (i = 0; i < len; i++) mem[addr + i] = wr_buf[i];
  write_blocks++;
  last_block = addr;
  last_data_result = 0x05;
  push_out(0x05);
  push_out(0); push_out(0); push_out(0); push_out(0);
  addr += len;
  write_addr = addr;
  if (write_multi && addr + blocklen <= SIZE) write_state = 1;
  else { write_multi = 0; write_state = 0; }
  wr_crc_n = 0;
}

static void send_r1(u8 r1) { push_out(0xFF); push_out(r1); }
static void send_r2(u8 r1) {
  push_out(0xFF); push_out(r1); push_out(idle ? 0x01 : 0x00);
}
static void send_r3(u8 r1, u32 val) {
  push_out(0xFF); push_out(r1);
  push_out((u8)(val >> 24)); push_out((u8)(val >> 16));
  push_out((u8)(val >> 8)); push_out((u8)val);
}

static void exec_command(const u8 *buf) {
  u32 idx = buf[0] & 0x3Fu;
  u32 arg = ((u32)buf[1] << 24) | ((u32)buf[2] << 16) | ((u32)buf[3] << 8) | (u32)buf[4];
  u8 crcByte = buf[5];
  int wasApp = app_cmd;
  int stopOk, crcOk, isAcmd, needCrc;
  u8 rx, idleBit, r1;
  u32 i;
  app_cmd = 0;
  stopOk = (crcByte & 1u) != 0;
  rx = (u8)((crcByte >> 1) & 0x7Fu);
  crcOk = (rx == crc7_buf(buf, 5));
  idleBit = idle ? 0x01 : 0x00;
  if (!present) return;
  if (pwr_clocks < 74) return;
  if (!spi_mode) {
    if (idx != 0 || wasApp) return;
    if (arg != 0 || !stopOk || !crcOk) return;
    reset_protocol();
    spi_mode = 1; idle = 1; pwr_clocks = 74;
    log_cmd(0, 0, 0, 0x01, 0, 0);
    send_r1(0x01);
    return;
  }
  needCrc = (idx == 0 || idx == 8 || crc_on);
  if (!stopOk || (needCrc && !crcOk)) {
    r1 = (u8)(0x08 | idleBit);
    crc_errors++;
    log_cmd(idx, wasApp && idx != 55, arg, r1, 0, 0x10);
    send_r1(r1);
    return;
  }
  if (idx == 0) {
    if (arg != 0) {
      r1 = (u8)(0x40 | idleBit);
      log_cmd(0, 0, arg, r1, 0, 0);
      send_r1(r1);
      return;
    }
    reset_protocol();
    spi_mode = 1; idle = 1; pwr_clocks = 74;
    log_cmd(0, 0, 0, 0x01, 0, 0);
    send_r1(0x01);
    return;
  }
  isAcmd = wasApp && idx != 55;
  if (idx == 55 && !isAcmd) {
    app_cmd = 1;
    log_cmd(55, 0, arg, idleBit, 0, 0);
    send_r1(idleBit);
    return;
  }
  if (isAcmd) {
    if (idx == 41) {
      const u32 ocrBase = 0x00FF8000u;
      if (initialized) {
        log_cmd(41, 1, arg, idleBit, 0, 0);
        send_r3(idleBit, 0x80000000u | ocrBase);
        return;
      }
      if (!idle) {
        log_cmd(41, 1, arg, 0x05, 0, 0x20);
        send_r1(0x05);
        return;
      }
      if (!init_started) { init_started = 1; init_countdown = INIT_CLOCKS; }
      if (init_countdown == 0) {
        initialized = 1; idle = 0;
        log_cmd(41, 1, arg, 0x00, 0, 0);
        send_r3(0x00, 0x80000000u | ocrBase);
      } else {
        log_cmd(41, 1, arg, 0x01, 0, 0);
        send_r3(0x01, ocrBase);
      }
      return;
    }
    if (idx == 6) {
      if (!initialized) {
        log_cmd(6, 1, arg, 0x04 | idleBit, 0, 0x20);
        send_r1((u8)(0x04 | idleBit));
        return;
      }
      if ((arg & 3u) != 0) {
        log_cmd(6, 1, arg, 0x40, 0, 0);
        send_r1(0x40);
        return;
      }
      log_cmd(6, 1, arg, 0, 0, 0);
      send_r1(0);
      return;
    }
    r1 = (u8)(0x04 | idleBit);
    illegal_count++;
    log_cmd(idx, 1, arg, r1, 0, 0x20);
    send_r1(r1);
    return;
  }
  switch (idx) {
  case 8:
    if (initialized) {
      log_cmd(8, 0, arg, 0x04, 0, 0x20);
      send_r1(0x04);
      return;
    }
    if ((arg & 0x0F00u) != 0x0100u) {
      log_cmd(8, 0, arg, 0x05, 0, 0x20);
      send_r1(0x05);
      return;
    }
    if_cond_ok = 1;
    log_cmd(8, 0, arg, 0x01, 0, 0);
    send_r3(0x01, 0x00000100u | (arg & 0xFFu));
    return;
  case 9:
  case 10:
    if (!initialized) {
      r1 = (u8)(0x04 | idleBit);
      log_cmd(idx, 0, arg, r1, 0, 0x20);
      send_r1(r1);
      return;
    }
    {
      const u8 *rp = (idx == 9) ? CSD_BYTES : CID_BYTES;
      u16 rcrc;
      push_out(0xFF); push_out(0x00); push_out(0xFF); push_out(0xFE);
      for (i = 0; i < 16; i++) push_out(rp[i]);
      rcrc = crc16_buf(rp, 16);
      push_out((u8)(rcrc >> 8)); push_out((u8)rcrc);
    }
    log_cmd(idx, 0, arg, 0, 0, 0x02);
    return;
  case 12:
    read_multi = 0; write_multi = 0; write_state = 0;
    outq_clear(); out_active = 0;
    wr_off = 0; wr_crc_n = 0;
    push_out(0xFF); push_out(0xFF); push_out(idleBit);
    log_cmd(12, 0, arg, idleBit, 0, 0);
    return;
  case 13:
    log_cmd(13, 0, arg, idleBit, 0, 0);
    send_r2(idleBit);
    return;
  case 16:
    if (!initialized) {
      r1 = (u8)(0x04 | idleBit);
      log_cmd(16, 0, arg, r1, 0, 0x20);
      send_r1(r1);
      return;
    }
    if (arg < 1 || arg > 512) {
      log_cmd(16, 0, arg, 0x40, 0, 0);
      send_r1(0x40);
      return;
    }
    blocklen = arg;
    log_cmd(16, 0, arg, 0, 0, 0);
    send_r1(0);
    return;
  case 17:
  case 18:
    if (!initialized) {
      r1 = (u8)(0x04 | idleBit);
      log_cmd(idx, 0, arg, r1, 0, 0x22);
      send_r1(r1);
      return;
    }
    if (arg > SIZE - blocklen) {
      log_cmd(idx, 0, arg, 0x20, 0, 0x22);
      send_r1(0x20);
      return;
    }
    last_block = arg;
    read_blocks++;
    if (idx == 17) {
      read_multi = 0;
      queue_block(arg, 1);
      log_cmd(17, 0, arg, 0, arg, 0x02);
    } else {
      read_multi = 1;
      read_next_addr = arg + blocklen;
      queue_block(arg, 1);
      if (read_next_addr + blocklen > SIZE) read_multi = 0;
      log_cmd(18, 0, arg, 0, arg, 0x42);
    }
    return;
  case 24:
  case 25:
    if (!initialized) {
      r1 = (u8)(0x04 | idleBit);
      log_cmd(idx, 0, arg, r1, 0, 0x24);
      send_r1(r1);
      return;
    }
    if (arg > SIZE - blocklen) {
      log_cmd(idx, 0, arg, 0x20, 0, 0x24);
      send_r1(0x20);
      return;
    }
    last_block = arg;
    write_addr = arg;
    write_multi = (idx == 25);
    write_state = 1;
    wr_off = 0; wr_crc = 0; wr_crc_n = 0;
    log_cmd(idx, 0, arg, 0, arg, idx == 25 ? 0x44 : 0x04);
    send_r1(0);
    return;
  case 32:
  case 33:
    if (!initialized) {
      r1 = (u8)(0x04 | idleBit);
      log_cmd(idx, 0, arg, r1, 0, 0x20);
      send_r1(r1);
      return;
    }
    if (arg >= SIZE) {
      log_cmd(idx, 0, arg, 0x20, 0, 0x20);
      send_r1(0x20);
      return;
    }
    if (idx == 32) erase_start = arg; else erase_end = arg;
    log_cmd(idx, 0, arg, 0, arg, 0);
    send_r1(0);
    return;
  case 38:
    if (!initialized) {
      r1 = (u8)(0x04 | idleBit);
      log_cmd(38, 0, arg, r1, 0, 0x20);
      send_r1(r1);
      return;
    }
    if (erase_start == 0xFFFFFFFFu || erase_end == 0xFFFFFFFFu || erase_start > erase_end) {
      log_cmd(38, 0, arg, 0x40, 0, 0);
      send_r1(0x40);
      return;
    }
    for (i = erase_start; i <= erase_end; i++) mem[i] = 0;
    erase_count++;
    erase_start = 0xFFFFFFFFu; erase_end = 0xFFFFFFFFu;
    log_cmd(38, 0, arg, 0, 0, 0);
    send_r1(0);
    return;
  case 58:
    {
      u32 ocr = 0x00FF8000u | (initialized ? 0x80000000u : 0u);
      log_cmd(58, 0, arg, idleBit, 0, 0);
      send_r3(idleBit, ocr);
    }
    return;
  case 59:
    crc_on = (arg & 1u) != 0;
    log_cmd(59, 0, arg, idleBit, 0, 0);
    send_r1(idleBit);
    return;
  default:
    r1 = (u8)(0x04 | idleBit);
    illegal_count++;
    log_cmd(idx, 0, arg, r1, 0, 0x20);
    send_r1(r1);
    return;
  }
}

static void input_byte(u8 b) {
  if (write_state == 2) {
    if (wr_off < blocklen) {
      wr_buf[wr_off++] = b;
      wr_crc = crc16_byte(wr_crc, b);
      return;
    }
    if (wr_crc_n < 2) wr_crc_rx[wr_crc_n++] = b;
    if (wr_crc_n == 2) {
      u32 rx = ((u32)wr_crc_rx[0] << 8) | wr_crc_rx[1];
      finish_write(rx);
    }
    return;
  }
  if (cmd_len) {
    cmd_buf[cmd_len++] = b;
    if (cmd_len == 6) {
      u8 buf[6];
      int i;
      for (i = 0; i < 6; i++) buf[i] = cmd_buf[i];
      cmd_len = 0;
      exec_command(buf);
    }
    return;
  }
  if ((b & 0xC0u) == 0x40u) {
    if (write_state == 1) { write_state = 0; write_multi = 0; }
    cmd_buf[0] = b; cmd_len = 1;
    return;
  }
  if (write_state == 1 && b == 0xFE) {
    write_state = 2;
    wr_off = 0;
    wr_crc = 0;
    wr_crc_n = 0;
  }
}

static void sck_rise(int cs, int mosi) {
  u8 b;
  if (!present) return;
  if (cs) {
    if (pwr_clocks < 74) pwr_clocks++;
    return;
  }
  if (spi_mode && !initialized && init_started && init_countdown > 0) init_countdown--;
  in_byte = ((in_byte << 1) | (u32)(mosi & 1)) & 0xFFu;
  in_bits++;
  if (in_bits == 8) {
    in_bits = 0;
    b = (u8)in_byte;
    in_byte = 0;
    input_byte(b);
  }
}
static void sck_fall(int cs) {
  if (!present || cs) return;
  if (out_active) {
    if (out_idx < 7) { out_idx++; return; }
    out_active = 0;
  }
  load_next_out();
}

void sdmon_set_pins(int s, int cs, int sck, int mosi, int cont) {
  int pcs = prev_cs, psck = prev_sck;
  s = s ? 1 : 0; cs = cs ? 1 : 0; sck = sck ? 1 : 0; mosi = mosi ? 1 : 0;
  sel = s; pin_cs = cs; pin_sck = sck; pin_mosi = mosi;
  contention = cont ? 1 : 0;
  if (!present) {
    prev_cs = cs; prev_sck = sck;
    return;
  }
  prev_cs = cs; prev_sck = sck;
  if (pcs == 1 && cs == 0) {
    outq_clear(); out_active = 0;
    in_bits = 0; in_byte = 0; cmd_len = 0;
    read_multi = 0; write_multi = 0; write_state = 0;
    wr_off = 0; wr_crc_n = 0;
  } else if (pcs == 0 && cs == 1) {
    outq_clear(); out_active = 0;
    in_bits = 0; in_byte = 0; cmd_len = 0;
    read_multi = 0; write_multi = 0; write_state = 0;
    wr_off = 0; wr_crc_n = 0;
  }
  if (psck == 0 && sck == 1) sck_rise(cs, mosi);
  else if (psck == 1 && sck == 0) sck_fall(cs);
}
int sdmon_do_line(void) {
  if (!present || !out_active) return 1;
  return (out_cur >> (7 - out_idx)) & 1;
}

void sdmon_info(u32 *o) {
  o[0] = present ? 1u : 0u;
  o[1] = spi_mode ? 1u : 0u;
  o[2] = idle ? 1u : 0u;
  o[3] = initialized ? 1u : 0u;
  o[4] = crc_on ? 1u : 0u;
  o[5] = blocklen;
  o[6] = SIZE;
  o[7] = BLOCKS;
  o[8] = pwr_clocks;
  o[9] = init_countdown;
  o[10] = read_multi ? 1u : 0u;
  o[11] = write_multi ? 1u : 0u;
  o[12] = (u32)write_state;
  o[13] = sel ? 1u : 0u;
  o[14] = pin_cs ? 1u : 0u;
  o[15] = pin_sck ? 1u : 0u;
  o[16] = pin_mosi ? 1u : 0u;
  o[17] = (sel ? sdmon_do_line() : 0) ? 1u : 0u;
  o[18] = contention ? 1u : 0u;
  o[19] = cmd_count;
  o[20] = read_blocks;
  o[21] = write_blocks;
  o[22] = erase_count;
  o[23] = crc_errors;
  o[24] = illegal_count;
  o[25] = last_cmd;
  o[26] = last_acmd;
  o[27] = last_arg;
  o[28] = last_r1;
  o[29] = last_block;
  o[30] = last_data_result;
  o[31] = erase_start;
  o[32] = erase_end;
  o[33] = log_seq;
  o[34] = log_count;
}

u32 *sdmon_logs(int limit) {
  u32 n = log_count;
  u32 i;
  sd_log *out = (sd_log *)log_buf;
  if (limit < 0) limit = 0;
  if ((u32)limit > n) limit = (int)n;
  log_out_n = (u32)limit;
  for (i = 1; i <= (u32)limit; i++) {
    u32 idx = (log_seq - i) & (LOG_MAX - 1u);
    out[i - 1] = log_ring[idx];
  }
  return (u32 *)log_buf;
}
int sdmon_log_count(void) { return (int)log_out_n; }
