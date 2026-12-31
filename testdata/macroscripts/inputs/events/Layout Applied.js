export function Input()
{
  this.Name = "Layout Applied";
  this.Description = "Triggers when the target layout is selected.";
  this.Options = [    
    {"property":"TargetLayout", "label":"Target Layout","type":"layoutname","default":""},
    {"property":"TriggerOnAny", "label":"Trigger on any effect change","type":"boolean","default":"false"},

  ];

  this.onApplication = function(event){
    //console.log(JSON.stringify(event))

    if(event.EventType != "Layout Changed"){
      return;
    }

    if(this.TriggerOnAny){
      block.trigger();
      return;
    }

    if(event.Data.LayoutName == this.TargetLayout){
      block.trigger();
    }
  }
}
