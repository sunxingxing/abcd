export function guarded(a, b, c) {
  let r = 1;
  try {
    r = a();
  } catch (e) {
    c(e);
  } finally {
    if (r > 0) b();
  }
  return r;
}
export function cert(factory, id) {
  let mgr = null;
  try {
    mgr = factory.getInstance().manager(id);
  } catch (e) {
  }
  return mgr;
}
export function closing(open, log) {
  let fd = -1;
  let ok = false;
  try {
    fd = open();
    ok = true;
  } catch (e) {
    log('open ' + e.message);
  } finally {
    if (fd > -1) {
      try {
        log('close ' + fd);
      } catch (e) {
        ok = false;
      }
    }
  }
  return ok;
}
