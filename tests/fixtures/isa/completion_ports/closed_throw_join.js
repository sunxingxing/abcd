export function run(items, a) {
  let saved = a.initial;
  try {
    try {
      for (const item of items) { if (a.test(item)) return a.value(item); }
      if (a.choice()) saved = a.exhausted();
    } finally {
      saved = a.cleanup(saved); a.consume(saved);
    }
  } catch (error) {
    return a.catch(error, saved);
  }
  return a.done(saved);
}
