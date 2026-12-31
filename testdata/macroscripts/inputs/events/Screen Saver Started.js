export function Input()
{
  	this.Name = "Screen Saver Started";
  	this.Description = "Triggers when windows starts displaying a Screen Saver. Uses process detection for anything ending in '.scr'. This may not trigger properly when the Screen Saver Settings page is open.";
  	this.Options = [    
	];

	// Might need these later if .scr detection is flaky
	// this.ScreenSaverNames = [
	// 	"Bubbles.scr",
	// 	"ssText3d.scr",
	// 	"Ribbons.scr",
	// 	"Mystify.scr",
	// 	"scrnsave.scr"
	// ]

  	this.onApplication = function(event){
        //console.log(JSON.stringify(event))

    	if(event.EventType != "Process Started"){
			return;
		}

		if(event.data.exeName.toLowerCase().endsWith(".scr")){
			block.trigger();
		}

    }
}
