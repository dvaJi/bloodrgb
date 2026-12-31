import { Base, TITLE } from "./helper.js";

export function Name() { return "relmod-test"; }
export function Probe() { return JSON.stringify({ v: Base() + 2, t: TITLE }); }
