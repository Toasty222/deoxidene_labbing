// The native plugin runs first. This one-element BigInt64Array borrows its total.
function update(total, frame) {
    total[0] += 2n;
}
