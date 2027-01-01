export function Input() {
  this.Name = "Application Started";
  this.Description = "When a program starts.";
  this.Options = [
    { property: "TargetEXE", label: "Program", type: "textfield", default: "notepad.exe", filter: ".*" },
    { property: "CaseSensitiveMatch", label: "Match upper and lower case", type: "boolean", default: "false" },
  ];
  this.onApplication = function (event) {
    const fold = (name) => (this.CaseSensitiveMatch ? name : name.toLowerCase());
    if (event.EventType === "Process Started" && fold(event.data.exeName) === fold(this.TargetEXE)) block.trigger();
  };
}
