export function direct(sink, api, data, unit) {
  return sink.create(data?.temp ? convertTemperature(api.format(data?.temp, unit) ?? '') + '°' : '');
}

export function captured(sink, api, state, convert) {
  return enabled => sink.create(enabled ? convert(api.format(state.data?.temp, state.unit) ?? '') : '');
}
