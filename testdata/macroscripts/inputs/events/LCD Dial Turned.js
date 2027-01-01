export function Input() {
  this.Name = "LCD Dial Turned";
  this.Description = "When a dial is turned.";
  this.Options = [
    { property: "TargetDevice", label: "Device, empty for any", type: "lcddevice", default: "" },
    { property: "DialIndex", label: "Dial, from 0", type: "number", default: "0", min: "0", max: "15" },
    { property: "Direction", label: "Direction", type: "combobox", default: "Any", values: ["Any", "Clockwise", "Counter-clockwise"] },
  ];
  this.onLcdInput = function (event) {
    const { control, device, index, ticks } = event.data;
    if (control !== "dial" || (this.TargetDevice && device !== this.TargetDevice) || index !== Number(this.DialIndex)) return;
    const way = { Any: ticks !== 0, Clockwise: ticks > 0, "Counter-clockwise": ticks < 0 };
    if (way[this.Direction]) block.trigger();
  };
}
