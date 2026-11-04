export async function restore(self, app, up, clone, log) {
  const upgrade = app.name.startsWith('0.0.0.0');
  const tag = self.getTag(upgrade);
  try {
    log(tag, 'start ' + app.name);
    if (upgrade) {
      await up.onRestore(self.context);
    } else {
      await clone.onRestore(self.context);
    }
    log(tag, 'end ' + app.name + ', code: ' + app.code);
  } catch (e) {
    self.reportFail(upgrade);
    log(tag, 'err: ' + e);
  }
  try {
    await self.after();
  } catch (e) {
    log(tag, 'after: ' + e);
  }
  return tag;
}
export async function twice(a, b, log) {
  try {
    await a();
  } catch (e) {
    log('a ' + e);
  }
  const r = await b();
  return r + 1;
}
