function run() {
  let s = 0;
  for (let i = 1; i <= 3000000; i++) s += i % 7;
  return s;
}
console.log(run());
