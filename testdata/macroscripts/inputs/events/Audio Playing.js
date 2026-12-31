export function Input()
{
    this.Name = "Audio Playing";
    this.Description = "Triggers when the current audio device starts or stops. This input has a 1 second debounce period.";
    this.Options = [    
      {"property":"TriggerOnStarted", "label":"Trigger on Audio Started","type":"boolean","default":"true"},
    ];

    this.onApplication = function(event){
      //console.log(JSON.stringify(event))
      if(event.EventType != "Audio Capture"){
        return;
      }

      if(event.Data.active == this.TriggerOnStarted){
        block.trigger();
      }

    }
}
