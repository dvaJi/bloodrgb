export function Input()
{
  this.Name = "LCD Profile Applied";
  this.Description = "Triggers when the target LCD profile is applied.";
  this.Options = [
    {"property":"TargetProfile", "label":"Target Profile","type":"lcdprofile","default":""},
    {"property":"TriggerOnAny", "label":"Trigger on any profile change","type":"boolean","default":"false"},
  ];

  this.onApplication = function(event){

    if(event.EventType != "LCD Profile Changed"){
      return;
    }

    if(this.TriggerOnAny){
      block.trigger();
      return;
    }

    if(event.Data.ProfileName == this.TargetProfile){
      block.trigger();
    }
  }
}
