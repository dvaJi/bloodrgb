export function Input()
{
  	this.Name = "System Resume";
  	this.Description = "Triggers when the system wakes from sleep or hibernation.";
  	this.Options = [];

  	this.onApplication = function(event){
    	//console.log(JSON.stringify(event))

		if(event.Sender != "SignalRGB" || event.SenderType != "System" || event.EventType != "System Resume"){
			return;
		}
		block.trigger();
    }
}
