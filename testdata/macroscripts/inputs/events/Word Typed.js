export function Input() {
  this.Name = "Word Typed";
  this.Description = "Triggers when a specified word is typed.";
  this.Options = [
    {
      property: "TargetWord",
      label: "Target Word",
      type: "textfield",
      default: "RGB",
    },
    //{"property":"MatchCase", "label":"Match Case","type":"boolean", "default": "false"},
    {
      property: "DeleteWord",
      label: "Delete Typed Word",
      type: "boolean",
      default: "false",
    },
  ];
  this.MatchCase = true;

  // Locals
  var presses = [];
  const ShiftModifiedKeys = {
    "/": "?",
    ".": ">",
    ",": "<",
    ";": ":",
    "'": '"',
    "[": "{",
    "]": "}",
    "\\": "|",
    "`": "~",
    1: "!",
    2: "@",
    3: "#",
    4: "$",
    5: "%",
    6: "^",
    7: "&",
    8: "*",
    9: "(",
    0: ")",
    "-": "_",
    "=": "+",
  };

  const ignoredKeys = [
    "Left Shift",
    "Right Shift",
    "Left Ctrl",
    "Right Ctrl",
    "Left Alt",
    "Right Alt",
  ];
  this.onKey = function (event) {
    // Don't Trigger anything if we don't have a target word
    if (this.TargetWord.length == 0) {
      presses = [];
      return;
    }
    // only count key presses
    if (event.data.released) {
      return;
    }

    // Handle Edge case keys
    if (ignoredKeys.includes(event.data.key)) {
      return;
    } else if (event.data.key == "Space") {
      presses.push(" ");
    } else if (event.data.key == "Back Space") {
      presses.pop();
    } else {
      if (event.data.shift) {
        presses.push(ShiftModifiedKeys[event.data.key] || event.data.key);
      } else {
        presses.push(event.data.key);
      }
    }

    while (presses.length > this.TargetWord.length) {
      presses.shift();
    }

    //console.log(this.TargetWord)
    //console.log(presses)

    var bMatch = true;
    for (var idx = 0; idx < this.TargetWord.length; idx++) {
      var wordLetter = this.TargetWord.charAt(idx);
      if (this.MatchCase) {
        var wordLetter = wordLetter.toUpperCase();
      }

      var inputLetter = presses[idx];
      if (wordLetter !== inputLetter) {
        bMatch = false;
        break;
      }
    }

    if (bMatch) {
      if (this.DeleteWord) {
        for (let i = 0; i < presses.length; i++) {
          keys.press("Back Space");
        }
      }
      block.trigger();
      presses = [];
      if (this.DeleteWord) {
        // eat current key press
        return true;
      }
    }

    return false;
  };
}
