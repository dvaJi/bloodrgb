import Serial from "@SignalRGB/serial";
export function Name() { return "Nollie1 fixture"; }
export function Version() { return "0.0.1"; }
export function VendorId() { return 0x16D5; }
export function ProductId() { return 0x2A01; }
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
export function ExplicitProbe() {
  const ok = Serial.connect({ portName: "COM9", baudRate: 115200, dataBits: 8, stopBits: "One", parity: "None" });
  const info = Serial.getDeviceInfo("COM9");
  const info2 = Serial.getDeviceInfo();
  return JSON.stringify({
    ok,
    connected: Serial.isConnected(),
    port: String(info.portName || ""),
    product: String(info.product || ""),
    noArgPort: String(info2.portName || ""),
  });
}
export function Initialize() {}
export function Render() {}
export function Shutdown() {}
