export function Action() {
  this.Name = "Activate Effect";
  this.Description = "Activates an installed effect.";
  this.Options = [
    {
      property: "SelectedEffect",
      label: "Effect",
      type: "effectname",
      default: "Rainbow",
    },
  ];

  this.onExecute = function () {
    let ActionURL = "effect/apply/" + this.SelectedEffect;
    //console.log(ActionURL)
    system.action(ActionURL);
  };
}
