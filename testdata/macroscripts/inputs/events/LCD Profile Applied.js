export function Input() {
  this.Name = "LCD Profile Applied";
  this.Description = "When an LCD profile is chosen.";
  this.Options = [
    { property: "TargetProfile", label: "Profile", type: "lcdprofile", default: "" },
    { property: "TriggerOnAny", label: "On every change", type: "boolean", default: "false" },
  ];
  this.onApplication = function (event) {
    if (event.EventType === "LCD Profile Changed" && (this.TriggerOnAny || event.Data.ProfileName === this.TargetProfile)) block.trigger();
  };
}
