export function Name() { return "SynWLED"; }
export function Version() { return "0.0.1"; }
export function Type() { return "network"; }
export function Publisher() { return "test"; }
export function Size() { return [1, 1]; }
export function ControllableParameters() { return []; }

export function DiscoveryService() {
  this.MDns = ["_wled._tcp.local."];
  this.forceDiscover = function (ip) {
    service.log("forcing " + ip);
    service.addController({
      id: "syn-1",
      name: "SynWLED",
      ip: ip,
      port: 80,
      streamingPort: 9,
      mac: "AA",
      hostname: "syn",
      deviceledcount: 8,
      defaultOn: true,
      defaultBri: 128
    });
  };
}

export function Initialize() {
  device.setName(controller.name);
  device.addFeature("udp");
  device.SetLedLimit(controller.deviceledcount);
  device.addChannel(controller.name, controller.deviceledcount);
}

export function Render() {
  const ch = device.channel(controller.name);
  const rgb = ch.getColors("Inline");
  const packet = [0x04, 0x02, 0x00, 0x00].concat(rgb);
  udp.send(controller.ip, controller.streamingPort, packet, 1);
}

export function Shutdown(suspend) {}

export function ShimProbe() {
  const a = { id: "u-1", name: "A", ip: "10.0.0.1", mac: "M1" };
  service.addController(a);
  const b = { id: "u-1", name: "A2", ip: "10.0.0.2", mac: "M1" };
  service.updateController(b);
  const replaced = service.controllers.length === 1 && service.getController("u-1") === b && service.controllers[0] === b;
  service.announceController(b);
  const announced = b.__announced === true;
  const ann_len = service.controllers.length;
  service.suppressController(b);
  const after_suppress = service.controllers.length === 0 && service.getController("u-1") === undefined;
  service.updateController(b);
  const stays_out = service.controllers.length === 0 && !service.hasController("u-1");
  const png_type = typeof service.png("x", 1, 2);
  service.addController(b);
  const re_added = service.controllers.length === 1;
  const linked = b.obj === b;
  return JSON.stringify({
    replaced, announced, ann_len, after_suppress, stays_out, re_added, linked, png_type
  });
}

export function XmlProbe() {
  const out = {
    threw: false,
    get_called: false, get_rs: -1, get_status: -1, get_text_len: -1, get_resp_len: -1,
    sync_called: false, sync_rs: -1,
    post_called: false, post_rs: -1, post_status: -1
  };
  try {
    if (typeof XmlHttp !== "object" || typeof XmlHttp.Get !== "function") {
      return JSON.stringify(out);
    }
    XmlHttp.Get("http://127.0.0.1:1/x", function (xhr) {
      out.get_called = true;
      out.get_rs = xhr.readyState;
      out.get_status = xhr.status;
      out.get_text_len = String(xhr.responseText === undefined ? "" : xhr.responseText).length;
      out.get_resp_len = String(xhr.response === undefined ? "" : xhr.response).length;
    });
    XmlHttp.Get("http://127.0.0.1:1/y", function (xhr) { out.sync_called = true; out.sync_rs = xhr.readyState; }, false);
    XmlHttp.Post("http://127.0.0.1:1/state", function (xhr) {
      out.post_called = true;
      out.post_rs = xhr.readyState;
      out.post_status = xhr.status;
    }, { on: false });
  } catch (e) {
    out.threw = true;
  }
  return JSON.stringify(out);
}
