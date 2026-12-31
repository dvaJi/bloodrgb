export function Action()
{
  this.Name = "Set Global Brightness";
  this.Description = "Sets Global Brightness to a target value"
  this.Options = [
    {"property":"TargetMode", "label":"Mode","type":"combobox",
     "values": [
       {"key":"Set",         "label":"Set"},
       {"key":"Increase By", "label":"Increase By"},
       {"key":"Decrease By", "label":"Decrease By"}
     ], "default": "Set"},
    {"property":"TargetBrightness", "label":"Brightness","type":"number", "min": 0, max: 100, default: 100},
  ];

  this.onExecute = function(){
    if(this.TargetMode === "Set"){
      signalrgb.SetGlobalBrightness(this.TargetBrightness);
      return;
    }

    let increase = this.TargetMode === "Increase By";
    if(increase){
      signalrgb.IncrementGlobalBrightness(this.TargetBrightness)
    }else{
      signalrgb.IncrementGlobalBrightness(-this.TargetBrightness)
    }
  }
}
