export function invoke(o, merge, method, url, config) {
  return o.request(merge(config || {}, {method, url, data: (config || {}).data}));
}
export function factory(merge, method) {
  return function(url, config) {
    return this.request(merge(config || {}, {method, url, data: (config || {}).data}));
  };
}
