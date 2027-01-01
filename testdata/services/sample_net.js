// A made-up network light that is looked up over HTTP, for tests.
export function Name() { return "Sample Net"; }
export function Type() { return "network"; }
export function Publisher() { return "bloodrgb"; }
export function Size() { return [1, 1]; }
export function ControllableParameters() {
  return [{ property: "whole", label: "One color", type: "boolean", default: "0" }];
}

export function DiscoveryService() {
  this.Initialize = function () { service.log("looking for sample lights"); };
  this.forceDiscover = function (ip) {
    const ask = new XMLHttpRequest();
    ask.open("GET", `http://${ip}:1/info`, false);
    ask.onreadystatechange = function () {
      if (ask.readyState !== 4 || ask.status !== 200) return;
      const said = JSON.parse(ask.response);
      service.addController({ id: said.mac, name: said.name, ip, port: 80, streamingPort: said.port, mac: said.mac, deviceledcount: said.count });
      service.announceController(service.getController(said.mac));
    };
    ask.send();
  };
}

export function Initialize() {
  device.setName(controller.name);
  device.addFeature("udp");
  device.SetLedLimit(controller.deviceledcount);
  device.addChannel(controller.name, controller.deviceledcount);
}

export function Render() {
  if (!controller.ip) return;
  const strip = device.channel(controller.name);
  const count = strip.ledCount;
  const rgb = whole ? device.createColorArray("#ffffff", count, "Inline") : strip.getColors("Inline");
  // Several lights in a packet, each packet with the number of its first one.
  for (let from = 0; from < count; from += 10) {
    udp.send(controller.ip, controller.streamingPort, [0x53, from >> 8, from & 255].concat(rgb.slice(from * 3, (from + 10) * 3)), 1);
  }
}

export function Shutdown() {}
