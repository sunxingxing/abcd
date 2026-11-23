import lazy { value as first, bump as changeFirst } from './dep.mjs';
import lazy secondDefault from './other.mjs';
import lazy { value as second } from './other.mjs';
export { value as eager } from './eager.mjs';
export * from './star.mjs';
export { first as renamed, first as alias, changeFirst, second as other, secondDefault as default };
