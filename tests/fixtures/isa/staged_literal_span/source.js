export async function direct(target, codec, model) {
  return target.open({ payload: codec.encode({ data: model?.source?.load() }) });
}

export async function suspend(target, codec, model, context) {
  return target.open({
    payload: codec.encode({ data: codec.encode(await model?.source?.load(), context) })
  });
}

export async function deep(target, codec, model) {
  return target.open({
    payload: codec.encode({ data: codec.encode({ data: codec.encode({
      data: codec.encode({ data: codec.encode({ data: model?.source?.load() }) })
    }) }) })
  });
}

export async function caught(target, codec, model) {
  try {
    return target.open({ payload: codec.encode({ data: await model?.source?.load() }) });
  } catch (error) {
    return target.failure(error);
  }
}
