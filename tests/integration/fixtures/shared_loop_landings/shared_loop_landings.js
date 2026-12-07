export function run(test, step, first, middle, end) {
  finish: {
    shared: {
      if (test('enter')) {
        while (true) {
          step();
          if (test('finish')) break finish;
          if (test('shared')) break shared;
          if (!test('repeat')) break;
        }
      }
      first();
    }
    middle();
  }
  return end();
}

export function runWithValues(test, step, first, middle, end) {
  let value = 1;
  finish: {
    shared: {
      if (test('enter')) {
        while (true) {
          value = step(value);
          if (test('finish')) break finish;
          if (test('shared')) break shared;
          if (!test('repeat')) break;
        }
      }
      value = first(value);
    }
    value = middle(value);
  }
  return end(value);
}
