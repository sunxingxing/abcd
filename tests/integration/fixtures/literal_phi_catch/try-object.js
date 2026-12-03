export async function probe(service, argument, report) {
  let result;
  try {
    result = (await service.verify(argument.uid, {mode: argument.mode}))[0] === service.granted;
  } catch (error) {
    report(error);
    result = false;
  }
  return result;
}
