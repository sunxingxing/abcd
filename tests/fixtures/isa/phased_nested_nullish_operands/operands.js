export async function right(log, e) {
  await 0;
  return log.e("T", "x" + (e?.stack ?? ""));
}

export function left(log, e) {
  try {
    return log.e("T", (e?.stack ?? "") + "x");
  } catch (q) {
    return "caught " + q.constructor.name;
  }
}
