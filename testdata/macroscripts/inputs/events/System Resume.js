export function Input() {
  this.Name = "System Resume";
  this.Description = "When the PC wakes up.";
  this.Options = [];
  this.onApplication = function (event) {
    if (event.EventType === "System Resume") block.trigger();
  };
}
