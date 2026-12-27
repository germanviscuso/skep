-- Eight pairs, each passing one message back and forth 20,000 times, a
-- message being a turn taken from a queue.
local queue, head, tail = {}, 1, 0
local done = 0
for pair = 1, 8 do
  tail = tail + 1
  queue[tail] = { pair, 20000 }
end
while head <= tail do
  local m = queue[head]
  queue[head] = nil
  head = head + 1
  if m[2] == 0 then
    done = done + 1
  else
    tail = tail + 1
    queue[tail] = { m[1], m[2] - 1 }
  end
end
print(done)
