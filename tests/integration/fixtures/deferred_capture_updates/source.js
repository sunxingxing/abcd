export function make(choose, publish, initial, update) {
  function load() {
    return configuration.level;
  }
  if (choose) publish(load);
  let configuration = initial();
  if (choose) configuration = update();
  return load;
}

export function initializeUndefined(choose, publish, initial, update) {
  function load() {
    return configuration;
  }
  if (choose) publish(load);
  let configuration;
  initial(load);
  if (choose) configuration = update();
  return load;
}

export function collectUntil(rows, visit) {
  const output = [];
  try {
    for (let i = 0; i < rows.length; ++i) {
      const rect = rows[i];
      if (rect.width() <= 0 || rect.height() <= 0) continue;
      let score = 0;
      visit(value => { score += rect.score(value); return score; });
      if (score > 0) {
        output.push(i);
        break;
      }
    }
  } catch (error) {
    output.push(error.message);
  }
  return output;
}
