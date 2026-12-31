export function Name() { return "Syn GPU Bound"; }
export function Type() { return "SMBUS"; }
export function DeviceType() { return "gpu"; }
export function Size() { return [2, 1]; }
export function LedNames() { return ["GPU"]; }
export function LedPositions() { return [[0, 0]]; }

let snap = {
    addrInit: -1,
    typeInit: "",
    sysInit: true,
    gpuInit: false,
    nvidiaInit: false,
    renders: 0,
    wrote: 0,
    wrc: 0,
};

export function Scan(bus) {
    return bus.IsNvidiaBus() ? [0x42] : [];
}

export function Initialize() {
    snap.addrInit = Number(bus.GetAddress());
    snap.typeInit = bus.Type();
    snap.sysInit = !!bus.IsSystemBus();
    snap.gpuInit = !!bus.IsGpuBus();
    snap.nvidiaInit = !!bus.IsNvidiaBus();
}

export function Render() {
    snap.renders += 1;
    snap.wrc = Number(bus.WriteByte(0x6C, 1));
    snap.wrote += 1;
}

export function Shutdown() {}

export function Probe() {
    return {
        addr: Number(bus.GetAddress()),
        type: bus.Type(),
        sys: !!bus.IsSystemBus(),
        gpu: !!bus.IsGpuBus(),
        nvidia: !!bus.IsNvidiaBus(),
        port: Number(bus.Port()),
        addrInit: snap.addrInit,
        typeInit: snap.typeInit,
        sysInit: snap.sysInit,
        gpuInit: snap.gpuInit,
        nvidiaInit: snap.nvidiaInit,
        renders: snap.renders,
        wrote: snap.wrote,
        wrc: snap.wrc,
        quick: Number(bus.WriteQuick(0x42)),
    };
}
