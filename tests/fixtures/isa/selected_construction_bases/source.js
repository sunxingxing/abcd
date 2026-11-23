export function direct(owner, input) {
  return owner.render(input.parent, input.kind === 1
    ? [{ icon: "share", action: () => input.share(), track: input.when ? input.track : undefined }]
    : input.kind === 2
      ? [{ icon: "edit", action: () => input.edit(), track: input.when ? input.track : undefined }]
      : []);
}

export function wrapped(owner, input) {
  return owner.render(input.parent, {
    title: input.title ? "active" : "idle",
    items: input.kind === 1
      ? [{ icon: "share", action: () => input.share(), track: input.when ? input.track : undefined }]
      : input.kind === 2
        ? [{ icon: "edit", action: () => input.edit(), track: input.when ? input.track : undefined }]
        : [],
  });
}

export function expose(input) {
  const item = { icon: "share", action: () => input.share() };
  input.expose(item);
  item.track = input.when ? input.track : undefined;
  return [item, item];
}
