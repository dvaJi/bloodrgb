export function Input()
{
  this.Name = "LCD Dial Turned";
  this.Description = "Triggers when a dial on an LCD device (for example a Stream Deck +) is turned.";

  this.Options = [
    {"property":"TargetDevice", "label":"LCD Device","type":"lcddevice","default":""},
    {"property":"DialIndex", "label":"Dial (0 = first)","type":"number","default":"0","min":"0","max":"15"},
    {"property":"Direction", "label":"Direction","type":"combobox","values":["Any","Clockwise","Counter-clockwise"],"default":"Any"},
  ];

  this.onLcdInput = function(event) {
    const data = event.data;

    if(data.control !== "dial" || data.ticks === 0){
      return;
    }

    if(this.TargetDevice !== "" && data.device !== this.TargetDevice){
      return;
    }

    if(Number(this.DialIndex) !== data.index){
      return;
    }

    // Positive ticks are clockwise, matching every encoder report we decode.
    if(this.Direction === "Clockwise" && data.ticks < 0){
      return;
    }

    if(this.Direction === "Counter-clockwise" && data.ticks > 0){
      return;
    }

    block.trigger();
  }
}
