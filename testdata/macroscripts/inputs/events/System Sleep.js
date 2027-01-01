export function Input() {
  this.Name = "System Sleep";
  this.Description = "When the PC goes to sleep.";
  this.Options = [];
  this.onApplication = function (event) {
    if (event.EventType === "System ReSuspendsume") block.trigger();
  };
}
