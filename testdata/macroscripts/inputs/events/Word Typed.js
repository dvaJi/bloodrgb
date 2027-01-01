export function Input() {
  this.Name = "Word Typed";
  this.Description = "When a word is typed.";
  this.Options = [
    { property: "TargetWord", label: "Word", type: "textfield", default: "RGB" },
    { property: "DeleteWord", label: "Delete it again", type: "boolean", default: "false" },
  ];
  let typed = "";
  this.onKey = function (event) {
    const key = event.data.key;
    if (event.data.released || /^(Left|Right) /.test(key)) return false;
    if (key === "Back Space") typed = typed.slice(0, -1);
    else typed += key === "Space" ? " " : key;
    typed = typed.slice(-this.TargetWord.length);
    if (!this.TargetWord || typed !== this.TargetWord.toUpperCase()) return false;
    if (this.DeleteWord) for (const _ of typed) keys.press("Back Space");
    typed = "";
    block.trigger();
    return this.DeleteWord;
  };
}
