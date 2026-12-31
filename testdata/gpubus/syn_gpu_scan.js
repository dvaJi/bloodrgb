export function Name() { return "Syn GPU Scan"; }
export function Type() { return "SMBUS"; }
export function DeviceType() { return "gpu"; }
export function Size() { return [2, 1]; }
export function LedNames() { return ["GPU"]; }
export function LedPositions() { return [[0, 0]]; }

let last = null;

export function Scan(bus) {
    last = {
        nvidia: !!bus.IsNvidiaBus(),
        gpuBus: !!bus.IsGpuBus(),
        system: !!bus.IsSystemBus(),
        vendor: Number(bus.Vendor()),
        subVendor: Number(bus.SubVendor()),
        product: Number(bus.Product()),
        subDevice: Number(bus.SubDevice()),
        port: Number(bus.Port()),
        name: String(bus.Name()),
    };
    if (!last.nvidia) return [];
    return [0x42];
}

export function Probe() { return last || {}; }
export function Initialize() {}
export function Render() {}
export function Shutdown() {}
