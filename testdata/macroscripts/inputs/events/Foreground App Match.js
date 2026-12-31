export function Input()
{
  	this.Name = "Foreground App Match";
  	this.Description = "Triggers when the active foreground application's executable or title contains the target text";
  	this.Options = [
    	{"property":"AppName", "label":"Contains String","type":"textfield", "filter": ".*","default":"League of Legends"},
    	{"property":"TriggerOnLeave", "label":"Trigger on Leave","type":"boolean","default":"false"},
		{"property":"MatchTarget", "label":"Match Target","type":"combobox","default":"Exe Name",
		 "values" : [
		   {"key":"Exe Name",     "label":"Exe Name"},
		   {"key":"Window Title", "label":"Window Title"}
		 ]},
		{"property":"MatchType", "label":"Match Style","type":"combobox","default":"Case Insensitive",
		 "values" : [
		   {"key":"Case Sensitive",   "label":"Case Sensitive"},
		   {"key":"Case Insensitive", "label":"Case Insensitive"},
		   {"key":"Exact Match",      "label":"Exact Match"}
		 ]},
  	];

	let targetAppFocused = false;
	this.onApplication = function(event){
        //console.log(JSON.stringify(event))

		if(event.EventType != "Foreground App Changed"){
			return;
		}

		let bNameMatch = false;
		let MatchString;
		switch (this.MatchTarget){
			case "Exe Name":{
				MatchString = event.data.exe
				break;
			}
			case "Window Title":{
				MatchString = event.data.title
				break;
			}
			default:
				MatchString = event.data.title
				break;
		}

		switch (this.MatchType) {
			case "Case Sensitive":
				bNameMatch = MatchString.includes(this.AppName)
				break;
			case "Case Insensitive":
				bNameMatch = MatchString.toLowerCase().includes(this.AppName.toLowerCase())
				break;
			case "Exact Match":
				bNameMatch = MatchString === this.AppName
				break;
			default:
				break;
		}


		let bShouldTrigger = false;
		if(bNameMatch){
			if(!this.TriggerOnLeave){
				bShouldTrigger = true
			}else{
				targetAppFocused = true;
			}
		}else{
			if(this.TriggerOnLeave && targetAppFocused){
				bShouldTrigger = true;
				targetAppFocused = false;
			}
		}

		if(bShouldTrigger){
			block.trigger();
		}
  	}

}
