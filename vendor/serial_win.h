// serial_win.h - Windows serial (COM) port backend exports for bloodrgb.
#ifndef BLOODRGB_SERIAL_WIN_H
#define BLOODRGB_SERIAL_WIN_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Enumerate present COM ports as a JSON array of names, e.g. ["COM1","COM3"].
int32_t serial_list_json(char *out, size_t cap);

// Open 8N1 / open with explicit framing. stop_bits_code: 0=1, 1=1.5, 2=2.
// parity_code: 0=None, 1=Odd, 2=Even, 3=Mark, 4=Space. Returns handle or 0.
int64_t serial_open(const char *port, int32_t baud);
int64_t serial_open_ex(const char *port, int32_t baud, int32_t data_bits, int32_t stop_bits_code, int32_t parity_code);

// Best-effort device metadata JSON for one port (empty result object on unknown ports).
int32_t serial_port_info_json(const char *port, char *out, int32_t cap);

int32_t serial_write(int64_t h, const uint8_t *data, size_t len);
int32_t serial_read(int64_t h, uint8_t *buf, size_t len, int32_t timeout_ms);
void serial_close(int64_t h);

#ifdef __cplusplus
}
#endif

#endif
