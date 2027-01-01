export function Action() {
  this.Name = "Set Global Brightness";
  this.Description = "Makes all lights brighter or darker.";
  this.Options = [
    { property: "TargetMode", label: "Mode", type: "combobox", default: "Set", values: ["Set", "Increase By", "Decrease By"].map((key) => ({ key, label: key })) },
    { property: "TargetBrightness", label: "Brightness", type: "number", default: 100, min: 0, max: 100 },
  ];
  this.onExecute = function () {
    const by = { "Increase By": 1, "Decrease By": -1 }[this.TargetMode];
    if (by) signalrgb.IncrementGlobalBrightness(by * this.TargetBrightness);
    else signalrgb.SetGlobalBrightness(this.TargetBrightness);
  };
}
