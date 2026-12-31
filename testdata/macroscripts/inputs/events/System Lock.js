export function Input() {
  this.Name = "System Lock";
  this.Description =
    "Triggers when the system is locked or unlocked. (Win + L)";
  this.Options = [
    {
      property: "TriggerOn",
      label: "Trigger on",
      type: "combobox",
      default: "Lock",
      values: ["Lock", "Unlock", "Toggle"],
    },
  ];

  this.onApplication = function (event) {
    //console.log(JSON.stringify(event));

    if (
      event.Sender != "SignalRGB" ||
      event.SenderType != "Input" ||
      event.EventType != "Session Lock"
    ) {
      return;
    }

    if (this.TriggerOn === "Toggle") {
      block.trigger();
      return;
    }

    if (event.data.locked && this.TriggerOn === "Lock") {
      block.trigger();
      return;
    }

    if (!event.data.locked && this.TriggerOn === "Unlock") {
      block.trigger();
      return;
    }
  };
}
