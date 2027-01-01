export function Input() {
  this.Name = "System Logoff";
  this.Description = "When you sign out.";
  this.Options = [];
  this.onApplication = function (event) {
    if (event.EventType === "System Logoff") block.trigger();
  };
}
