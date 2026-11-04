export function notify(listeners, ev, log) {
  for (const l of listeners) {
    try {
      l.on(ev);
    } catch (e) {
      log('fail: ' + e.message);
    }
  }
  return listeners.length;
}
export function sumSafe(items, stats) {
  for (const it of items) {
    try {
      stats.total = stats.total + it.value();
    } catch (e) {
      stats.failed = stats.failed + 1;
    }
  }
  return stats;
}
