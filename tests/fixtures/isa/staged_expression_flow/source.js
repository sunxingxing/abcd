export async function text(sink, model, input) {
    return sink.assign(sink.base(), {
        category: "entry",
        index: input,
        info: { id: model.id },
        hint: model.nav?.get("hint")?.toString(),
        label: "" + (model.nav?.get("label") ?? model.fallback?.id ?? "") + "",
        suffix: "" + (model.nav?.get("suffix") ?? "default") + "",
    });
}

export function property(sink, model, input) {
    try {
        return sink.assign(input, {
            name: (model.nav?.get("label") ?? model.fallback ?? model.defaultItem).name,
        });
    } catch (error) {
        return sink.fail(error);
    }
}

export async function number(sink, model, input) {
    let saved = sink.base();
    saved = sink.assign(saved, {
        score: (model.nav?.get("score") ?? model.fallback?.id ?? 0) * input,
    });
    return new Promise(resolve => resolve(saved));
}
