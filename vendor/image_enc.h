#pragma once
#include <stddef.h>
#include <stdint.h>

// Encode w x h RGB pixels for LCD devices. Return a malloc'd buffer and its size in
// *len, or NULL when out of memory.
uint8_t *img_jpeg(const uint8_t *rgb, int w, int h, int quality, size_t *len);
uint8_t *img_bmp(const uint8_t *rgb, int w, int h, size_t *len);
