export function Input() {
  this.Name = "System Idle";
  this.Description = "When nobody used the PC for a while, or somebody is back.";
  this.Options = [
    { property: "TriggerOnReturn", label: "When coming back", type: "boolean", default: "false" },
    { property: "IdleMinutes", label: "Minutes", type: "textfield", default: "5", filter: "^[0-9]+$" },
  ];
  let away = false;
  let last = 0;
  this.onApplication = function (event) {
    if (event.EventType !== "System Idle Time") return;
    const now = event.data.idleTime;
    const left = !away && now > this.IdleMinutes * 60;
    const back = away && now < last;
    if (left || back) away = left;
    last = now;
    if (this.TriggerOnReturn ? back : left) block.trigger();
  };
}
