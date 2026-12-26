/* Strict SD card model (SPI mode, 4 MiB SDSC) — C port of sim/sdcard.js. */
#ifndef SDMON_H
#define SDMON_H
#include <stdint.h>

void sdmon_init(void);
void sdmon_power_cycle(void);
void sdmon_set_present(int on);
void sdmon_format(void);
void sdmon_load_done(void);
uint8_t *sdmon_mem(void);
uint32_t sdmon_size(void);

void sdmon_set_pins(int sel, int cs, int sck, int mosi, int contention);
int  sdmon_do_line(void);

void sdmon_info(uint32_t *out);
uint32_t *sdmon_logs(int limit);
int  sdmon_log_count(void);
#endif
