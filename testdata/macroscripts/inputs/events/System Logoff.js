export function Input()
{
  	this.Name = "System Logoff";
  	this.Description = "Triggers when Logging out of your Windows user account";
  	this.Options = [];

  	this.onApplication = function(event){
    	//console.log(JSON.stringify(event))
		
		if(event.Sender != "SignalRGB" || event.SenderType != "System" || event.EventType != "System Logoff"){
			return;
		}
		block.trigger();

    }
}
