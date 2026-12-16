// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

export function bind(panel, actions, factory, history) {
  return () => {
    const choice = panel.choice;
    if (choice === actions.PUBLISH || choice === actions.PREVIEW) {
      if (panel.offset < 0 || panel.count === 0) {
        panel.warn("range");
        return;
      }
      if (panel.choice === actions.PUBLISH && !panel.pages.length) {
        panel.warn("empty");
        return;
      }
    }
    const editor = factory.open();
    switch (choice) {
      case actions.PUBLISH: editor.publish(panel.pages); break;
      case actions.PREVIEW: editor.preview(panel.offset, panel.count); break;
      case actions.RESET: editor.reset(); break;
      case actions.COPY: editor.copy(); break;
      case actions.SAVE: editor.save(); break;
      case actions.LOAD: editor.load(); break;
      case actions.PRINT: editor.print(); break;
      default: return;
    }
    history.info(panel.choice);
  };
}
