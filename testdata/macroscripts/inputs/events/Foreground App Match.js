export function Input() {
  this.Name = "Foreground App Match";
  this.Description = "When the program in front has a text in its name.";
  this.Options = [
    { property: "AppName", label: "Text", type: "textfield", default: "League of Legends", filter: ".*" },
    { property: "TriggerOnLeave", label: "When leaving it", type: "boolean", default: "false" },
    { property: "MatchTarget", label: "Look in", type: "combobox", default: "Exe Name", values: [{ key: "Exe Name", label: "Program" }, { key: "Window Title", label: "Title" }] },
    { property: "MatchType", label: "How", type: "combobox", default: "Case Insensitive", values: [{ key: "Case Sensitive", label: "Same case" }, { key: "Case Insensitive", label: "Any case" }, { key: "Exact Match", label: "The whole text" }] },
  ];
  let inFront = false;
  this.onApplication = function (event) {
    if (event.EventType !== "Foreground App Changed") return;
    const text = this.MatchTarget === "Exe Name" ? event.data.exe : event.data.title;
    const was = inFront;
    if (this.MatchType === "Exact Match") inFront = text === this.AppName;
    else if (this.MatchType === "Case Sensitive") inFront = text.includes(this.AppName);
    else inFront = text.toLowerCase().includes(this.AppName.toLowerCase());
    if (this.TriggerOnLeave ? was && !inFront : inFront) block.trigger();
  };
}
