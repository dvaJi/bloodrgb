export function Input()
{
    this.Name = "Effect Applied";
    this.Description = "Triggers when an effect is applied.";
    this.Options = [    
      {"property":"TargetEffect", "label":"Target Effect","type":"effectname","default":"Rainbow"},
      {"property":"TriggerOnAny", "label":"Trigger on any effect change","type":"boolean","default":"false"},
    ];

    this.onApplication = function(event){
      //console.log(JSON.stringify(event))
      if(event.EventType != "Effect Changed"){
        return;
      }

      if(this.TriggerOnAny){
        block.trigger();
        return;
      }

      if(event.Data.EffectName == this.TargetEffect){
        block.trigger();
      }
    }
}
