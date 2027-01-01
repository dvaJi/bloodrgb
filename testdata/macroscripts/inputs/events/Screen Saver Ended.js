export function Input() {
  this.Name = "Screen Saver Ended";
  this.Description = "When a screen saver ends.";
  this.Options = [];
  this.onApplication = function (event) {
    if (event.EventType === "Process Ended" && /\.scr$/i.test(event.data.exeName)) block.trigger();
  };
}
