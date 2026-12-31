// Synthetic SMBUS plugin fixture whose Scan throws.
export function Name() { return "Throw Scan"; }
export function Publisher() { return "bloodrgb-tests"; }
export function Type() { return "SMBUS"; }
export function DeviceType() { return "ram"; }
export function Size() { return [1, 1]; }
export function Scan(bus) { throw new Error("scan boom"); }
