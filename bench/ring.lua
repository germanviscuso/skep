-- A token goes round a ring of 64 coroutines until it has made 300,000
-- hops. A send puts the receiver and the token on a run queue; the loop at
-- the bottom resumes each receiver in turn.
local N, HOPS = 64, 300000
local queue, head, tail = {}, 1, 0

local function send(to, k)
  queue[tail + 1] = to
  queue[tail + 2] = k
  tail = tail + 2
end

local nodes = {}
for i = 1, N do
  local nxt = i % N + 1
  local count = 0
  nodes[i] = coroutine.wrap(function(k)
    while true do
      count = count + 1
      if k == 0 then
        print("done")
      else
        send(nxt, k - 1)
      end
      k = coroutine.yield()
    end
  end)
end

send(1, HOPS)
while head <= tail do
  local to, k = queue[head], queue[head + 1]
  queue[head], queue[head + 1] = nil, nil
  head = head + 2
  nodes[to](k)
end
