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
