export function Input()
{
  this.Name = "Key Pressed";
  this.Description = "Triggers when the selected key is pressed.";
  
  this.Options = [    
    {"property":"targetKeyCombo", "label":"Target Key","default":"None","type":"keycode"},
    {"property":"eatOrig", "label":"Discard Original Keypress","type":"boolean","default":"false"},
    {"property":"TriggerOnRelease", "label":"Trigger on Release","type":"boolean","default":"false"},
    //{"property":"AllowRepeats", "label":"Trigger Repeatedly When Held","type":"boolean","default":"false"},
  ];
  
  this.onKey = function(event) {
    //console.log(JSON.stringify(event));
    //console.log(`Wanted: [${this.targetKeyCombo}], Received [${event.data.keyString}]`)
    //console.log([this.TriggerOnRelease, event.data.released])

    // Only trigger if the Key Event matches the Trigger State the user wants
    if(this.TriggerOnRelease != event.data.released){
      // We should probably eat the opposing event
      return;
    }

    if(event.data.keyString === this.targetKeyCombo){
      block.trigger();
      return this.eatOrig;
    }
  }

}
