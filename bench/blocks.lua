local function map(t, f) local r = {} for i = 1, #t do r[i] = f(t[i]) end return r end
local function fold(t, a, f) for i = 1, #t do a = f(a, t[i]) end return a end
local function run() local data = {} for i = 1, 1000 do data[i] = i end local total = 0
  for r = 1, 300 do total = total + fold(map(data, function(x) return x * 2 end), 0, function(a, x) return a + x end) end return total end
print(run())
