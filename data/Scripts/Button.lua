-- Press E at it: it opens the doors (script Door, "By A Button") that have the same Name.
local name = choice("Name", {"A", "B", "C", "D"})
local step = param("Step On It", false, "On: it works when you step on it, without E.")

local function press(prop)
  send("button " .. name)
  prop:offset(0, 0, -0.03)
  after(0.3, function() prop:reset() end)
end

function use(prop) if not step then press(prop) end end
function touch(prop) if step then press(prop) end end
