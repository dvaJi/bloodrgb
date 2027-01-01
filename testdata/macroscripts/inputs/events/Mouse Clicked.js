export function Input() {
  this.Name = "Mouse Clicked";
  this.Description = "When a mouse button is pressed.";
  this.Options = [
    { property: "TargetButton", label: "Button", type: "mousecode", default: "None" },
    { property: "TargetState", label: "On Release", type: "boolean", default: false },
  ];
  this.onMouse = function (event) {
    if (event.EventType === "Mouse" && event.data.button === this.TargetButton && event.data.released === this.TargetState) block.trigger();
  };
}
