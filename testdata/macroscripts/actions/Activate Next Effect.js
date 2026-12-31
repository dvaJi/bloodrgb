export function Action() {
  this.Name = "Activate Next Effect";
  this.Description = "Activates the next Effect in the queue.";
  this.Options = [];

  this.onExecute = function () {
    signalrgb.SelectNextEffect();
  };
}
