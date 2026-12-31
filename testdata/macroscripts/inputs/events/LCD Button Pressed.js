export function Input()
{
  this.Name = "LCD Button Pressed";
  this.Description = "Triggers when a key on a multi-screen LCD device (for example a Stream Deck) is pressed.";

  this.Options = [
    {"property":"TargetDevice", "label":"LCD Device","type":"lcddevice","default":""},
    {"property":"ScreenIndex", "label":"Screen (0 = first)","type":"number","default":"0","min":"0","max":"63"},
    {"property":"TriggerOnRelease", "label":"Trigger on Release","type":"boolean","default":"false"},
  ];

  this.onLcdInput = function(event) {
    const data = event.data;

    if(data.control !== "key"){
      return;
    }

    // An empty device means "any LCD with keys" — a user with one deck should
    // not have to pick it.
    if(this.TargetDevice !== "" && data.device !== this.TargetDevice){
      return;
    }

    // Only the edge the user asked for. `pressed` is true on the way down.
    if(this.TriggerOnRelease === data.pressed){
      return;
    }

    // `screen`, not `index`. The index is what the hardware reported (panel
    // space); `screen` is the canvas cell, which is the number the LCD editor
    // labels each screen with. They disagree once the panel is rotated, and the
    // user is typing a number they read off the editor.
    if(Number(this.ScreenIndex) === data.screen){
      block.trigger();
    }
  }
}
