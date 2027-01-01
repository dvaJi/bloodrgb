export function Action() {
  this.Name = "Play/Pause Canvas";
  this.Description = "Stops the lights, or lets them go on.";
  this.Options = [
    { property: "TargetMode", label: "Mode", type: "combobox", default: "Toggle", values: [{ key: "Toggle", label: "Switch" }, { key: "Play", label: "Play" }, { key: "Pause", label: "Pause" }] },
  ];
  this.onExecute = function () {
    const paused = this.TargetMode === "Toggle" ? !signalrgb.GetCanvasPauseState() : this.TargetMode === "Pause";
    signalrgb.SetCanvasPauseState(paused);
  };
}
