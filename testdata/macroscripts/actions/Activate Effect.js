export function Action() {
  this.Name = "Activate Effect";
  this.Description = "Plays one effect.";
  this.Options = [
    { property: "SelectedEffect", label: "Effect", type: "effectname", default: "Rainbow" },
  ];
  this.onExecute = function () {
    system.action("effect/apply/" + this.SelectedEffect);
  };
}
