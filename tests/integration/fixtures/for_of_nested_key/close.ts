export function run(table, sink) {
  const cards = [];
  const templates = [];
  for (const key of table?.items || []) {
    if (key.old) sink.release(key.old);
    key.id = key.generateId();
    cards.push(key.card);
    let duplicate = false;
    for (const previous of templates) {
      if (previous.templateId == key.card?.templateId) {
        duplicate = true;
        break;
      }
    }
    if (!duplicate) templates.push(sink.template(key.info));
  }
  return sink.done(cards, templates);
}
