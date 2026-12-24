-- W of SERIES-PART2.md: strings, tables, the string library, a file call, a caught error, a garbage collection
local t = {}
for i = 1, 2000 do t[i] = string.format("%04d:%s", i, string.rep("x", i % 17)) end
table.sort(t, function(a, b) return a > b end)
print("W table " .. #t .. " first " .. t[1])
local n = 0
for w in ("the quick brown fox jumps over the lazy dog"):gmatch("%a+") do n = n + #w end
print("W words " .. n .. " " .. ("slm-os"):upper():reverse() .. " " .. ("a,b,c"):gsub(",", ";"))
local ok, e = pcall(function() local x = nil; return x.y end)
print("W caught " .. tostring(ok) .. " " .. tostring(e):match("attempt to index[^(]*"))
local before = collectgarbage("count"); t = nil; collectgarbage()
print("W gc " .. tostring(collectgarbage("count") < before))
print("W cpus " .. slm.cpu_count() .. " policy " .. slm.sched_policy())
if slm.shell_exec then slm.shell_exec("write /mnt/files/w-lua.txt written-from-lua"); slm.shell_exec("cat /mnt/files/w-lua.txt") end
print("W done")
