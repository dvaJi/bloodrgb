export function Input() {
  this.Name = "Screen Saver Started";
  this.Description = "When a screen saver starts.";
  this.Options = [];
  this.onApplication = function (event) {
    if (event.EventType === "Process Started" && /\.scr$/i.test(event.data.exeName)) block.trigger();
  };
}
