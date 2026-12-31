export function Input() {
  this.Name = "Mouse Clicked";
  this.Description = "Triggers when the specified mouse button is pressed.";

  this.Options = [
    //{"property":"TargetButton", "label":"Target Button","type":"combobox","default":"Left Click", "values": ["Left Click", "Middle Click", "Right Click"]},
    {
      property: "TargetButton",
      label: "Target Button",
      type: "mousecode",
      default: "None",
    },
    {
      property: "TargetState",
      label: "Trigger On Release",
      type: "boolean",
      default: false,
    },
    {
      property: "eatOrig",
      label: "Discard Original Button Press",
      type: "boolean",
      default: false,
    },
  ];

  // Left Down 513
  // Left Up 514
  // Right Down 516
  // Right Up 517
  // Middle Down 519
  // Middle Up 520

  // var ButtonCodes = {
  //   "Left Click" : 513,
  //   "Middle Click" : 519,
  //   "Right Click" : 516,
  // }

  this.onMouse = function (event) {
    //console.log(JSON.stringify(event));

    if (event.EventType != "Mouse") {
      return;
    }

    if (event.data.released !== this.TargetState) {
      return;
    }

    let PressedButton = event.data.button;

    //let desiredCode = ButtonCodes[this.TargetButton] + (this.TargetState ? 1 : 0)
    //if(PressedButton == desiredCode){
    if (PressedButton == this.TargetButton) {
      block.trigger();

      // Maybe shouldn't let users disable the left mouse button
      // if(this.eatOrig && !(PressedButton === "Left Click" || event.Data.buttonCode === 512 || event.Data.buttonCode === 513)){
      //   return true
      // }
    }
  };
}
