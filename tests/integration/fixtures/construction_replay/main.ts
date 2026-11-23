import { state, sessions } from "./eager.mjs";
import lazy { logger } from "./log.mjs";
import lazy { convert } from "./convert.mjs";

export class View {
  run() {
    return logger.exposure("id", state.get().label, state.get().requestType || "",
      sessions.session(), this.search?.id || "", this.item?.showType || "",
      this.item?.extInfo ? convert(this.item?.extInfo) : {});
  }
}
