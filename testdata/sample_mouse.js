// A made-up mouse with eight lights, for tests and `bloodrgb run --sim`.
const LIGHTS = [
  ["Wheel", 3, 0], ["Logo", 3, 6],
  ["Left 1", 0, 1], ["Left 2", 0, 3], ["Left 3", 0, 5],
  ["Right 1", 6, 1], ["Right 2", 6, 3], ["Right 3", 6, 5],
];

export function Name() { return "Sample Mouse"; }
export function Publisher() { return "bloodrgb"; }
export function VendorId() { return 0x1234; }
export function ProductId() { return [0x0650, 0x0651]; }
export function Size() { return [7, 7]; }
export function DefaultPosition() { return [240, 120]; }
export function DefaultScale() { return 1.5; }
export function LedNames() { return LIGHTS.map((l) => l[0]); }
export function LedPositions() { return LIGHTS.map((l) => [l[1], l[2]]); }
export function Validate(endpoint) { return endpoint.interface === 0; }

export function ControllableParameters() {
  return [
    { property: "mode", group: "lighting", label: "Mode", type: "combobox", values: ["Canvas", "Forced"], default: "Canvas" },
    { property: "forced", group: "lighting", label: "Forced color", type: "color", default: "#009bde" },
    { property: "off_color", group: "lighting", label: "Color when closed", type: "color", default: "#000000" },
    { property: "dpi", group: "mouse", label: "DPI", type: "number", min: "200", max: "12000", step: "50", default: "800" },
    { property: "send_dpi", group: "mouse", label: "Set the DPI", type: "boolean", default: "0" },
    { property: "send_delay1", group: "", label: "Pause between reports", type: "number", min: "0", max: "20", default: "1" },
  ];
}

function show(pick) {
  LIGHTS.forEach((light, i) => {
    const [r, g, b] = pick(light);
    device.write([0x00, 0x21, i, r, g, b], 65);
    device.pause(send_delay1);
  });
  device.send_report([0x00, 0x22, LIGHTS.length], 65);
}

export function Initialize() {
  if (send_dpi) device.write([0x00, 0x30, dpi / 50], 65);
}

export function Render() {
  show((light) => (mode === "Forced" ? hexToRgb(forced) : device.color(light[1], light[2])));
}

export function Shutdown() {
  show(() => hexToRgb(off_color));
}
