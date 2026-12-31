export function Input()
{
  	this.Name = "System Sleep";
  	this.Description = "Triggers when your system goes into sleep or hibernates.";
  	this.Options = [];

  	this.onApplication = function(event){
    	//console.log(JSON.stringify(event))
		if(event.Sender != "SignalRGB" || event.SenderType != "System" || event.EventType != "System ReSuspendsume"){
			return;
		}
		block.trigger();
    }
}
