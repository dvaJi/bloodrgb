export function Input() {
  this.Name = "Key Pressed";
  this.Description = "When a key is pressed.";
  this.Options = [
    { property: "targetKeyCombo", label: "Target Key", type: "keycode", default: "None" },
    { property: "eatOrig", label: "Keep it from other programs", type: "boolean", default: "false" },
    { property: "TriggerOnRelease", label: "On Release", type: "boolean", default: "false" },
  ];
  this.onKey = function (event) {
    if (event.data.keyString !== this.targetKeyCombo || event.data.released !== this.TriggerOnRelease) return false;
    block.trigger();
    return this.eatOrig;
  };
}
