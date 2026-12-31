export function Action()
{
  this.Name = "Play/Pause Canvas";
  this.Description = "Plays or Pauses the currently playing Effect."
  this.actions = {
    "Toggle": () => {
      signalrgb.SetCanvasPauseState(!signalrgb.GetCanvasPauseState())
    },
    "Play": () => {signalrgb.SetCanvasPauseState(false);},
    "Pause": () => {signalrgb.SetCanvasPauseState(true);}
  }

  this.Options = [
    {"property":"TargetMode", "label":"Mode","type":"combobox",
     "values": [
       {"key":"Toggle", "label":"Toggle"},
       {"key":"Play",   "label":"Play"},
       {"key":"Pause",  "label":"Pause"}
     ], "default": "Toggle"},
  ];

  this.onExecute = function(){
      this.actions[this.TargetMode]();
  }
}
