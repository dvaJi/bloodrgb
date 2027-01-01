// A made-up device with a 16x16 screen, used by lcd_faces_tests.blood.
export function Name() { return "Test Screen"; }
export function VendorId() { return 0x1234; }
export function ProductId() { return 0x5678; }
export function Size() { return [2, 2]; }

let last = {};
export function Initialize() { device.setSize([11, 11]); }
export function Render() {
  const bmp = device.getImageBuffer(0, 0, 11, 11, { outputWidth: 16, outputHeight: 16, format: "BMP" });
  const jpeg = device.getImageBuffer(0, 0, 11, 11, { outputWidth: 16, outputHeight: 16 });
  const old = device.getImageBuffer(0, 0, 11, 11, 16, 16, "RGB");
  const flipped = device.getImageBuffer(0, 0, 11, 11, { outputWidth: 16, outputHeight: 16, flipH: true, format: "RGB" });
  const flat = device.ConvertColorToImageBuffer("#102030", 2, 1, "RGB");
  last = { bmp, jpeg, old, flipped, flat };
  device.write([1], 8);
}
export function Shutdown() {}
export function Look() {
  return {
    bmp_len: last.bmp.length, bmp_mark: last.bmp[0] * 256 + last.bmp[1],
    jpeg_mark: last.jpeg[0] * 256 + last.jpeg[1],
    jpeg_end: last.jpeg[last.jpeg.length - 2] * 256 + last.jpeg[last.jpeg.length - 1],
    first: last.old.slice(0, 3), last: last.old.slice(-3), flipped: last.flipped.slice(0, 3), flat: last.flat,
    png: device.getImageBuffer(0, 0, 11, 11, { format: "PNG" }).length,
    bad: device.getImageBuffer(0, 0, 0, NaN, {}).length + device.getImageBuffer(0, 0, 11, 11, { outputWidth: 100000 }).length,
  };
}
