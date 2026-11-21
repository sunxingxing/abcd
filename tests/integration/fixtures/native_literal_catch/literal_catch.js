export function createFilesDir(consume, report, path) {
  const parts = path.split('/');
  const dir = parts[parts.length - 2];
  const file = parts[parts.length - 1];
  const normalized = file.replace(new RegExp('\\\\', 'g'), '');
  const base = path + '/data';
  const directories = [base, base + '/' + dir, base + '/' + dir + '/' + normalized];
  try {
    directories.forEach(directory => consume(directory));
  } catch (error) {
    report('cannot create: ' + JSON.stringify(error));
  }
  return {file, normalized};
}
