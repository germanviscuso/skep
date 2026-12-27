-- The same work eight times over, gathered. Lua does it in turn.
local function fib(n)
  if n < 2 then return n end
  return fib(n - 1) + fib(n - 2)
end

local sum = 0
for _ = 1, 8 do sum = sum + fib(25) end
print(sum)
