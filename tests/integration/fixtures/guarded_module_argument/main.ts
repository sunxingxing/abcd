import lazy { token, extra } from "./dep.mjs";

export function run(logger, model) {
  try {
    return logger.report(model.head, token, model.before, extra,
      model.item?.kind || "empty", model.tail?.code ?? "missing");
  } catch (error) {
    return error.message;
  }
}
