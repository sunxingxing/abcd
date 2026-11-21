import {Builder} from 'compound_builder';

export function construct(receiver, build, input, suffix) {
  try {
    return receiver.observe(new build([
      { value: input.first },
      { value: input.inner?.value ?? '' },
      { value: input.last },
    ]), suffix());
  } catch (error) {
    return error;
  }
}

export function fromModule(receiver, input) {
  try {
    return receiver.observe(new Builder("constant", [input.get("key") ?? ""]));
  } catch (error) {
    return error;
  }
}

export function withObject(receiver, input, before) {
  try {
    return receiver.observe(before(), {
      items: [
        { value: input.first ?? '', callback: () => input.start() },
        { value: input.last, callback: () => input.end() },
      ],
    });
  } catch (error) {
    return error;
  }
}
