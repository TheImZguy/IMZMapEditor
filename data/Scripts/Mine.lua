-- Blows up when you come near it, and is there again after a while.
local near = param("Near", 2, 0.5, 30, 0.5, "Metres from you.")
local size = param("Size", 1, 0.1, 5, 0.1, "Of the explosion.")
local back = param("Comes Back", 10, 0, 600, 5, "Seconds. 0: never.")
local hide = param("Buried", false, "You don't see it until it's too late.")
local gone = false

local function show(prop, yes)
  prop:visible(yes and not hide)
  prop:solid(yes and not hide)
end

function start(prop) show(prop, true) end

function update(prop, dt)
  if gone or player.editing() or prop:distance(player.pos()) > near then return end
  gone = true
  prop:explode(size)
  show(prop, false)
  if back > 0 then
    after(back, function() gone = false show(prop, true) end)
  end
end
