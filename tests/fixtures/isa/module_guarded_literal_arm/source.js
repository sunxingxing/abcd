import {factory} from "./dependency.js";
export function attempt(target, source) {
  return target.method({value: source.a ? (source.test() ? source.yes() : undefined) : factory.no({x: source.x})});
}
