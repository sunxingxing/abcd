export function factory(o, make) {
  let saved;
  return {
    run() {return o.m(saved = make(), o.tail);},
    selected(flag) {saved = o.m(make(), flag ? o.tail : undefined); return saved;},
    guarded() {try {return o.m(saved = make(), o.tail);} catch (error) {return [saved, error];}},
    read() {return saved;},
    set(value) {saved = value;}
  };
}
export function deferred(call, make) {
  const read = () => value;
  const result = make(read);
  let value = result;
  return call(result, read);
}
export function deferredGuarded(call, make) {
  const read = () => value;
  const result = make(read);
  let value = result;
  try {return call(result, read);} catch (error) {return [value, error];}
}

export function optionalFactory(log) {
  let current;
  return {
    run() {try {if (current) {log.info(); current?.invalidate(); current = null;}} catch (error) {log.error(error);}},
    get() {return current;},
    set(value) {current = value;}
  };
}
