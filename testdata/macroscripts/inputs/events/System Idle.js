export function Input()
{
  	this.Name = "System Idle";
  	this.Description = "Triggers when the system enters or exits an Idle state.";
  	this.Options = [
		{"property":"TriggerOnReturn", "label":"Trigger on Return","type":"boolean","default":"false"},
		{"property":"IdleMinutes", "label":"Idle Time (Minutes)","type":"textfield", "filter": "^\\d+$","default":"5"},
	];
	this.currentIdleTime = 0;
	this.idle = false;
  	this.onApplication = function(event){
    	//console.log(JSON.stringify(event))

		if(event.Sender != "SignalRGB" || event.SenderType != "Input" || event.EventType != "System Idle Time"){
			return;
		}

		let idleTime = event.data.idleTime;

		if(!this.idle && idleTime > (this.IdleMinutes * 60)){
			this.idle = true;
			if(!this.TriggerOnReturn){
				block.trigger();
			}
		}

		if(this.idle && idleTime < this.currentIdleTime){
			this.idle = false;
			if(this.TriggerOnReturn){
				block.trigger();
			}
		}

		this.currentIdleTime = idleTime;
    }
}
