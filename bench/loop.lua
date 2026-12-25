local function run() local s = 0 for i = 1, 3000000 do s = s + (i % 7) end return s end
print(run())
