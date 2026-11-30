export async function read(rows, consume) {
    for (const row of rows) {
        const [first, second] = row;
        await consume(first, second);
    }
}

export async function choose(rows, consume) {
    try {
        for (const row of rows) {
            const [first, second] = row;
            await consume(first, second);
        }
    } catch (error) {
        await consume(error);
    }
}
