// Synthetic SMBUS plugin fixture: Scan(bus) returns a mixed list without any
// real SMBus I/O (only benign bus getters).
export function Name() { return "Syn Scan"; }
export function Publisher() { return "bloodrgb-tests"; }
export function Type() { return "SMBUS"; }
export function DeviceType() { return "ram"; }
export function Size() { return [1, 1]; }
export function Scan(bus) {
	const system = bus.IsSystemBus();
	const t = bus.Type();
	const sysName = bus.Name();
	if (typeof t !== "string" || typeof sysName !== "string" || typeof system !== "boolean") {
		return [];
	}
	return [0x42, 0x43, "bad", 0x200, 0x42];
}
