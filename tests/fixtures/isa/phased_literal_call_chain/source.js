export function attempt(target, source, value, done, failed) {
  try {
    return target.method({first: value, second: source?.field}).then(done).catch(failed);
  } catch (error) { return error; }
}
