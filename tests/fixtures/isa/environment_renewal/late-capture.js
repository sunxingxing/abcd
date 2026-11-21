export function collect(items, renderer, observe) {
  for (let i = 0; i < items.length; ++i) {
    const item = items[i];
    const tag = observe('tag', item);
    renderer.setOnFinish(() => observe('finish', item, result, tag));
    const result = renderer.load(item);
    observe('iteration', item, result);
  }
}
