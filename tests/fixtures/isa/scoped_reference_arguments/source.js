export function conjunction(target, owner) {
  return target.width(owner.config?.width && Number(owner.config?.width) !== 0 ? Number(owner.config?.width) : 'auto');
}

export function disjunction(target, owner) {
  return target.width(owner.config?.flag || Number(owner.config?.width) !== 0 ? Number(owner.config?.width) : 'auto');
}

export function argumentsAroundSelection(target, owner) {
  return target.width(owner.prefix, owner.config?.width && Number(owner.config?.width) !== 0 ? Number(owner.config?.width) : 'auto', owner.suffix);
}

export function closure(target, owner) {
  return () => target.width(owner.config?.width && Number(owner.config?.width) !== 0 ? Number(owner.config?.width) : 'auto');
}

export function loop(target, owner, count) {
  let last;
  for (let index = 0; index < count; ++index) {
    last = target.width(owner.config?.width && Number(owner.config?.width) !== 0 ? Number(owner.config?.width) : 'auto');
  }
  return last;
}
