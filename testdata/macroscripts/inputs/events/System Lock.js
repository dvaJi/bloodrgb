export function Input() {
  this.Name = "System Lock";
  this.Description = "When the PC is locked or unlocked.";
  this.Options = [
    { property: "TriggerOn", label: "When", type: "combobox", default: "Lock", values: ["Lock", "Unlock", "Toggle"] },
  ];
  this.onApplication = function (event) {
    if (event.EventType === "Session Lock" && ["Toggle", event.data.locked ? "Lock" : "Unlock"].includes(this.TriggerOn)) block.trigger();
  };
}
