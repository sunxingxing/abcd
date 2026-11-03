// Object-literal methods created inside class member bodies, capturing the
// member's parameters (an RPC-callback shape common in generated services).
export class Service {
  static call(svc, cb) {
    return svc.exec({ onSuccess(r) { cb('ok', r, this.tag); return 1; }, onError(e) { cb('err', e); return 2; }, tag: 's' });
  }
  wrap(x) { return { get() { return x; }, set(v) { x = v; return this; } }; }
}
