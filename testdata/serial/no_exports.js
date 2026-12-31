import Serial from "@SignalRGB/serial";
export function Name() { return "Plain serial fixture"; }
export function Version() { return "0.0.1"; }
export function Publisher() { return "test"; }
export function Type() { return "serial"; }
export function Size() { return [1, 1]; }
export function ControllableParameters() { return []; }
export function ConnectProbe() {
  const ok = Serial.connect({ baudRate: 115200, dataBits: 8, stopBits: "One", parity: "None" });
  const info = Serial.getDeviceInfo();
  return JSON.stringify({
    ok,
    connected: Serial.isConnected(),
    infoPort: String(info.portName || ""),
    infoVid: Number(info.vendorId || 0),
    infoPid: Number(info.productId || 0),
    infoProduct: String(info.product || ""),
  });
}
export function Initialize() {}
export function Render() {}
export function Shutdown() {}
