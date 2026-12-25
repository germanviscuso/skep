-- 100,000 questions put to another coroutine one after another. Asking is a
-- resume and answering is a yield, which is the direct way to do this in Lua:
-- there is no queue and no object standing for the answer.
local ASKS = 100000

local counter = coroutine.wrap(function(n)
  local count = 0
  while true do
    count = count + n
    n = coroutine.yield(count)
  end
end)

for _ = 1, ASKS do
  counter(1)
end
print("done")
