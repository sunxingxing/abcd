export function concatenate(record, key) {
  const item = record[key];
  return 'a=' + item.a + ', b=' + (item.b ?? '') + ', c=' + (item.c ?? '') + ', d=' + item.d;
}

export function argumentsOf(record, key, run) {
  const item = record[key];
  return run('a=' + item.a, item.b ?? '', item.c || '', item.d);
}

export function conditional(record, key, choose) {
  const item = record[key];
  return 'a=' + item.a + ', selected=' + (choose() ? (item.b ?? item.c) : item.d) + ', c=' + item.c;
}

export function conditionalWrite(record, key, choose) {
  let saved;
  const value = choose() ? (saved = record[key]).a : saved;
  return [value, saved?.d];
}
