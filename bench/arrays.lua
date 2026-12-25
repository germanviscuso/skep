local function sieve(n) local flags = {} for i = 1, n do flags[i] = true end local count = 0
  for i = 2, n do if flags[i] then count = count + 1 local k = i + i while k <= n do flags[k] = false k = k + i end end end return count end
local last = 0 for r = 1, 10 do last = sieve(100000) end print(last)
