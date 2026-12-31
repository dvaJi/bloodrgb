// Synthetic SMBUS plugin fixture for bound-address tests: no real SMBus I/O.
let initInfo = { addr: -1, type: "", sys: false };
let renders = 0;

export function Name() { return "Syn Bound"; }
export function Publisher() { return "bloodrgb-tests"; }
export function Type() { return "SMBUS"; }
export function DeviceType() { return "motherboard"; }
export function Size() { return [2, 1]; }
export function LedNames() { return ["L1", "L2"]; }
export function LedPositions() { return [[0, 0], [1, 0]]; }

export function Initialize() {
	initInfo = {
		addr: Number(bus.GetAddress()),
		type: String(bus.Type()),
		sys: !!bus.IsSystemBus(),
	};
}

export function Render() {
	renders += 1;
	device.write([1, 2, 3, 4], 4);
}

export function Shutdown(SystemSuspending) {}

export function Probe() {
	return {
		addr: Number(bus.GetAddress()),
		type: String(bus.Type()),
		sys: !!bus.IsSystemBus(),
		init_addr: initInfo.addr,
		init_type: initInfo.type,
		init_sys: initInfo.sys,
		renders: renders,
	};
}
