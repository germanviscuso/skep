function run() {
  const data = Array.from({ length: 1000 }, (_, i) => i + 1);
  let total = 0;
  for (let r = 0; r < 300; r++) {
    total += data.map((x) => x * 2).reduce((a, x) => a + x, 0);
  }
  return total;
}
console.log(run());
