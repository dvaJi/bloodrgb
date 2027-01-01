export function Input() {
  this.Name = "Layout Applied";
  this.Description = "When a layout is chosen.";
  this.Options = [
    { property: "TargetLayout", label: "Layout", type: "layoutname", default: "" },
    { property: "TriggerOnAny", label: "On every change", type: "boolean", default: "false" },
  ];
  this.onApplication = function (event) {
    if (event.EventType === "Layout Changed" && (this.TriggerOnAny || event.Data.LayoutName === this.TargetLayout)) block.trigger();
  };
}
