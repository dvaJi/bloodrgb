export function Input() {
  this.Name = "Application Ended";
  this.Description = "When a program ends.";
  this.Options = [
    { property: "TargetEXE", label: "Program", type: "textfield", default: "notepad.exe", filter: ".*" },
    { property: "CaseSensitiveMatch", label: "Match upper and lower case", type: "boolean", default: "false" },
  ];
  this.onApplication = function (event) {
    const fold = (name) => (this.CaseSensitiveMatch ? name : name.toLowerCase());
    if (event.EventType === "Process Ended" && fold(event.data.exeName) === fold(this.TargetEXE)) block.trigger();
  };
}
