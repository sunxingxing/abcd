import { flags } from "./deps";

export function read(o) {
  return o.send({ staticValue: 1, enabled: (flags.visible, 1472511) });
}

export function call(o) {
  return o.send({ staticValue: 1, enabled: (flags.run(), 1472511) });
}

export function two(o, value, later) {
  return o.send({ first: (flags.visible, flags.run(), value) },
                { second: (flags.count, value) }, later());
}

export function same(o) {
  return o.send({ staticValue: 1, enabled: flags.visible ? 1472511 : 1472511 });
}
