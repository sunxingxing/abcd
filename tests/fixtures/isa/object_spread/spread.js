export function copy(source) { return {before: 1, ...source, after: 2}; }
export function multiple(a, b) { return {...a, fixed: 7, ...b}; }
export function ordered(first, source, last) { return {a: first(), ...source(), z: last()}; }
export function nested(source) { return {outer: {head: 0, ...source, tail: 3}}; }
export function overwrite(source) { return {a: 1, ...source, a: 9}; }
export function empty(source) { return {...source}; }
export function discarded(source) { ({...source}); return 4; }

export function emit(settings, inputs, consumer) {
  const entry = {
    bizType: 'migration',
    eventId: settings.event(),
    level: settings.level,
    extParam1: settings.initial,
    ...(settings.first ? inputs.left : inputs.right),
    ...(settings.second && inputs.middle),
    ...(settings.third || inputs.last),
  };
  return consumer.log(entry);
}
