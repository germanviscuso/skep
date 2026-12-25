local Counter = {} Counter.__index = Counter
function Counter.bump(self) self.count = self.count + 1 end
function Counter.get(self) return self.count end
local Child = setmetatable({}, {__index = Counter}) Child.__index = Child
local function run(c) for i = 1, 1000000 do c:bump() c:bump() end return c:get() end
print(run(setmetatable({count = 0}, Child)))
