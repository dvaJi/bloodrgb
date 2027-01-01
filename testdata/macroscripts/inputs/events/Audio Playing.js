export function Input() {
  this.Name = "Audio Playing";
  this.Description = "When sound starts or stops.";
  this.Options = [
    { property: "TriggerOnStarted", label: "When it starts", type: "boolean", default: "true" },
  ];
  this.onApplication = function (event) {
    if (event.EventType === "Audio Capture" && event.Data.active === this.TriggerOnStarted) block.trigger();
  };
}
