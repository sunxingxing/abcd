export function dispatchStatement(key, arg, step) {
  ({
    tag: 'object',
    nil: null,
    bad: 42,
    [step('define-key', 'run')]: function(value) {
      step('call', this.tag + ':' + value);
    },
  })[step('lookup-key', key)]?.(step('arg', arg));
}

export function emptyObjectStatement(key, arg, step) {
  ({})[step('empty-key', key)]?.(step('empty-arg', arg));
}

export function hoistedLoopInit(key, arg, limit, step) {
  let i = 0;
  for (({
    tag: 'loop',
    nil: null,
    [step('loop-define', 'run')]: function(value) {
      step('loop-call', this.tag + ':' + value);
    },
  })[step('loop-key', key)]?.(step('loop-arg', arg)); i < limit; i++) {
    step('body', i);
  }
}

export function chainedAndDotted(key, arg, step) {
  ({
    nested: {
      tag: 'nested',
      nil: null,
      run: function(value) {
        step('nested-call', this.tag + ':' + value);
      },
    },
  }).nested[step('nested-key', key)]?.(step('nested-arg', arg));

  ({
    [step('chain-define', 'run')]: () => () => {
      step('chain-call', arg);
    },
  })[step('chain-key', key)]?.()?.();
}

export function valuePositions(key, arg, step) {
  const first = {
    tag: 'init',
    nil: null,
    bad: 42,
    [step('init-define', 'run')]: function(value) {
      step('init-call', this.tag + ':' + value);
      return this.tag + ':' + value;
    },
  }[step('init-key', key)]?.(step('init-arg', arg));

  let second = 'before';
  second = {
    tag: 'assign',
    nil: null,
    bad: 42,
    [step('assign-define', 'run')]: function(value) {
      step('assign-call', this.tag + ':' + value);
      return this.tag + ':' + value;
    },
  }[step('assign-key', key)]?.(step('assign-arg', arg));

  return [first, second];
}
