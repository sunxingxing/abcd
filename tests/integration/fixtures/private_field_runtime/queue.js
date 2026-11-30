const Queue = globalThis.abcdOracleConstructor;
const queue = new Queue();
const empty = [queue.size, queue.peek(), queue.dequeue()];
const symbols = Object.getOwnPropertySymbols(queue);
const initial = symbols.map(key => [key.description, queue[key]]);
const descriptors = symbols.map(key => {
  const {configurable, enumerable, writable} = Object.getOwnPropertyDescriptor(queue, key);
  return [configurable, enumerable, writable];
});
const prototype = Queue.prototype;
const generator = function* () {};
const intrinsic = Object.getPrototypeOf(generator.prototype);
const methods = [prototype[Symbol.iterator], prototype.drain].map(method => [
  method.name, method.length, Object.getPrototypeOf(method) === Function.prototype,
  Object.hasOwn(method, 'prototype'), Object.getPrototypeOf(method.call(queue)) === intrinsic,
]);
let override;
class ObservedConstruction extends Queue {
  clear() {
    override = [this.size, Object.getOwnPropertySymbols(this).map(key => this[key])];
  }
}
new ObservedConstruction();
queue.enqueue(undefined);
queue.enqueue(2);
queue.enqueue(3);
const queued = [queue.size, queue.peek(), [...queue]];
const drain = queue.drain();
const drained = [drain.next(), drain.return('stopped'), queue.size, [...queue]];
queue.clear();
queue.enqueue({value: 'stored'});
const cleared = [queue.size, queue.peek(), queue.dequeue(), queue.size];
globalThis.abcdOracleTrace = JSON.stringify({empty, initial, descriptors, methods, override, queued, drained, cleared});
