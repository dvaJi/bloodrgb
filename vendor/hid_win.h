#pragma once
#include <stdint.h>

// Enumerate present HID devices as a JSON array. Returns bytes written (excluding
// the trailing NUL) or -(needed) when the buffer is too small, negative on error.
int32_t hid_list_json(char *out, int32_t cap);

// Open a HID device by its device interface path. Returns an opaque handle, 0 on failure.
int64_t hid_open(const char *path);
void hid_close(int64_t handle);

// Write an output report (WriteFile, report id is byte 0 of data).
int32_t hid_write_report(int64_t handle, const uint8_t *data, int32_t len);
// HidD_SetOutputReport.
int32_t hid_send_output(int64_t handle, const uint8_t *data, int32_t len);
// Blocking read with timeout in milliseconds; returns bytes read, -1 on timeout/error.
int32_t hid_read_timeout(int64_t handle, uint8_t *buf, int32_t len, int32_t timeout_ms);
// HidD_GetFeature.
int32_t hid_get_feature(int64_t handle, uint8_t *buf, int32_t len);
// HidD_SetFeature.
int32_t hid_set_feature(int64_t handle, const uint8_t *data, int32_t len);
// HID caps (usage page, usage, interface, report byte lengths) as a JSON object.
int32_t hid_caps_json(int64_t handle, char *out, int32_t cap);
// HID endpoint list as a JSON array of {collection, interface, usage, usage_page}.
int32_t hid_endpoints_json(int64_t handle, char *out, int32_t cap);
