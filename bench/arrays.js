function sieve(n) {
  const flags = new Array(n + 1).fill(true);
  let count = 0;
  for (let i = 2; i <= n; i++) {
    if (flags[i]) {
      count += 1;
      for (let k = i + i; k <= n; k += i) flags[k] = false;
    }
  }
  return count;
}
let last = 0;
for (let r = 0; r < 10; r++) last = sieve(100000);
console.log(last);
