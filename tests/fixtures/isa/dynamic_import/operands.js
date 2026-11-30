export async function call(base, options, request, value) {
  return base.finish(options.kind, await (await import(request())).task.run(value));
}

export async function checked(base, options, request, value, onError) {
  try {
    return base.finish(options.kind, await (await import(request())).task.run(value));
  } catch (error) {
    return onError(error);
  }
}

export async function construct(base, options, request, value) {
  return new base.Finish(options.kind, await (await import(request())).task.run(value));
}

export async function independent(base, request, after) {
  const promise = import(request());
  after();
  return base.finish('prefix', await promise);
}
