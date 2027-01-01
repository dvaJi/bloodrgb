export function Input() {
  this.Name = "LCD Button Pressed";
  this.Description = "When a key with a screen is pressed.";
  this.Options = [
    { property: "TargetDevice", label: "Device, empty for any", type: "lcddevice", default: "" },
    { property: "ScreenIndex", label: "Screen, from 0", type: "number", default: "0", min: "0", max: "63" },
    { property: "TriggerOnRelease", label: "On Release", type: "boolean", default: "false" },
  ];
  this.onLcdInput = function (event) {
    const { control, device, pressed, screen } = event.data;
    if (control !== "key" || (this.TargetDevice && device !== this.TargetDevice)) return;
    if (screen === Number(this.ScreenIndex) && pressed !== this.TriggerOnRelease) block.trigger();
  };
}
