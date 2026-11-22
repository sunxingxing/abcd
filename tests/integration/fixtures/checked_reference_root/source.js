export function setup(probe, initial, helper) {
  const comparison = key => {
    try {
      return helper.isArray(options.alwaysArray)
        ? options.alwaysArray.indexOf(options[key + 'Key']) !== -1
        : options.alwaysArray;
    } catch (error) { return error; }
  };
  const branch = key => {
    try {
      if (helper.isArray(options.alwaysArray)
        ? options.alwaysArray.indexOf(options[key + 'Key']) !== -1
        : options.alwaysArray) return 'yes';
      return 'no';
    } catch (error) { return error; }
  };
  const shortCircuit = key => {
    try {
      return helper.isArray(options.alwaysArray) && options.alwaysArray.indexOf(options[key + 'Key']) !== -1;
    } catch (error) { return error; }
  };
  const replace = value => { options = value; };
  probe(comparison, branch, shortCircuit, replace);
  let options = initial;
  return {comparison, branch, shortCircuit};
}
