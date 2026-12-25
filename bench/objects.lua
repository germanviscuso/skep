local P = {} P.__index = P
function P.sum(self) return self.x + self.y end
local function run() local total = 0 for i = 1, 600000 do local o = setmetatable({x = i, y = 1}, P) total = total + o:sum() end return total end
print(run())
