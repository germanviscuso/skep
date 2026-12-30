class P {
  constructor(x, y) { this.x = x; this.y = y; }
  sum() { return this.x + this.y; }
}
function run() {
  let total = 0;
  for (let i = 1; i <= 600000; i++) {
    const o = new P(i, 1);
    total += o.sum();
  }
  return total;
}
console.log(run());
