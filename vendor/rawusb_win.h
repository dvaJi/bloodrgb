#pragma once
#include <stdint.h>
#include <stddef.h>

// Enumerate present USB device interfaces (GUID_DEVINTERFACE_USB_DEVICE) as a
// JSON array of {"path","vendorId","productId","product","winusb"}. Entries
// without a parseable VID_/PID_ in their interface path are skipped. `winusb`
// is true when the interface can be opened and initialized with WinUSB.
// Returns bytes written (excluding the trailing NUL), -(needed) when `cap` is
// too small, or another negative value on error.
int32_t rusb_list_json(char *out, size_t cap);

// Open a WinUSB device by its device interface path. Returns an opaque handle,
// 0 on failure (empty/invalid path, device not WinUSB-bound, winusb.dll
// unavailable).
int64_t rusb_open(const char *path);
void rusb_close(int64_t handle);

// USB control transfer. `request_type & 0x80` selects device-to-host (IN):
// reads min(len, out_cap) bytes into `out`. Otherwise host-to-device (OUT):
// writes `len` bytes from `data`. Waits at most `timeout_ms` (negative waits
// indefinitely). Returns bytes transferred (>= 0) or a negative error; -1 on
// timeout/invalid handle.
int32_t rusb_control_transfer(int64_t handle, int32_t request_type, int32_t request,
                              int32_t value, int32_t index, const uint8_t *data,
                              int32_t len, int32_t timeout_ms,
                              uint8_t *out, int32_t out_cap);

// USB bulk transfer. `endpoint & 0x80` selects an IN pipe: reads
// min(len, out_cap) bytes into `out`. Otherwise an OUT pipe: writes `len` bytes
// from `data`. Waits at most `timeout_ms` (negative waits indefinitely).
// Returns bytes transferred (>= 0) or a negative error.
int32_t rusb_bulk_transfer(int64_t handle, int32_t endpoint, const uint8_t *data,
                           int32_t len, int32_t timeout_ms,
                           uint8_t *out, int32_t out_cap);
