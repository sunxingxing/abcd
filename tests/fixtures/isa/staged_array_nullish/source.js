export function collect(input, request) {
  const result = {again: input.again};
  result.list = [
    {key: 'a', value: input.first},
    {key: 'b', value: input.second},
    {key: 'c', value: input.primary ?? input.fallback ?? ''},
    {key: 'd', value: input.last},
  ];
  return request(result);
}
export function construct(input) {
  return [
    {key: 'a', value: input.first},
    {key: 'b', value: input.second},
    {key: 'c', value: input.primary ?? input.fallback ?? ''},
    {key: 'd', value: input.last},
  ];
}
export function direct(input) {
  return [input.first, input.primary ?? input.fallback ?? '', input.last];
}
export function separated(input, request) {
  return request({
    early: input.a ? input.b && input.c : input.d || input.e,
    list: [
      {key: 'a', value: input.first},
      {key: 'b', value: input.second},
      {key: 'c', value: input.primary ?? input.fallback ?? ''},
      {key: 'd', value: input.last},
    ],
    end: input.again,
  });
}
