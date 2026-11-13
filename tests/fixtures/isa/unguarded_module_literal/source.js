import * as state from './dependency.js';
export function attempt(target, source) {
  return target.method({first: source.first, value: state.value.item, last: source.last});
}
