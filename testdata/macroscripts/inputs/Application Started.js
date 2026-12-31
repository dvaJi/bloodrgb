export function Input()
{
  	this.Name = "Application Started";
  	this.Description = "Triggers when starting a specific application. The exe name must be the full process name including the .exe if applicable";
  	this.Options = [    
    	{"property":"TargetEXE", "label":"Target EXE name","type":"textfield", "filter": ".*","default":"notepad.exe"},
    	{"property":"CaseSensitiveMatch", "label":"Case Sensitive Match","type":"boolean", "default":"false"},
	];

  	this.onApplication = function(event){
        //console.log(JSON.stringify(event))

    	if(event.EventType != "Process Started"){
			return;
		}

		let bShouldTrigger = false;
		if(this.CaseSensitiveMatch){
			bShouldTrigger = event.data.exeName == this.TargetEXE
		}else{
			bShouldTrigger = event.data.exeName.toLowerCase() == this.TargetEXE.toLowerCase()
		}

      	if(bShouldTrigger){
        	block.trigger();
      	}
    }
}
