// Synthetic SMBUS plugin fixture whose Scan returns a non-array string.
export function Name() { return "Bad Scan"; }
export function Publisher() { return "bloodrgb-tests"; }
export function Type() { return "SMBUS"; }
export function DeviceType() { return "ram"; }
export function Size() { return [1, 1]; }
export function Scan(bus) { return "oops"; }
