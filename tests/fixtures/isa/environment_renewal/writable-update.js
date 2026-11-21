export function collect(items, renderer, observe) {
  for (let i = 0; i < items.length; i = renderer.advance(i)) {
    const item = items[i];
    renderer.keep(() => observe(item, value), next => {
      value = next;
      return value;
    });
    let value = renderer.load(item);
    observe(item, value);
  }
}
