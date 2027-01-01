export function Action() {
  this.Name = "Activate Next Effect";
  this.Description = "Plays the effect after this one.";
  this.Options = [];
  this.onExecute = function () {
    signalrgb.SelectNextEffect();
  };
}
