-- Eight counters, 40,000 messages apiece, each message a turn of its own:
-- a queue for each counter, worked through in order.
local counters = {}
for i = 1, 8 do counters[i] = { count = 0, queue = {}, n = 0 } end
for _ = 1, 40000 do
  for i = 1, 8 do
    local c = counters[i]
    c.n = c.n + 1
    c.queue[c.n] = "tick"
  end
end
local sum = 0
for i = 1, 8 do
  local c = counters[i]
  for k = 1, c.n do
    if c.queue[k] == "tick" then c.count = c.count + 1 end
  end
  sum = sum + c.count
end
print(sum)
