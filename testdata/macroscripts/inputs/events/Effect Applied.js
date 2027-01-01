export function Input() {
  this.Name = "Effect Applied";
  this.Description = "When an effect starts.";
  this.Options = [
    { property: "TargetEffect", label: "Effect", type: "effectname", default: "Rainbow" },
    { property: "TriggerOnAny", label: "On every change", type: "boolean", default: "false" },
  ];
  this.onApplication = function (event) {
    if (event.EventType === "Effect Changed" && (this.TriggerOnAny || event.Data.EffectName === this.TargetEffect)) block.trigger();
  };
}
