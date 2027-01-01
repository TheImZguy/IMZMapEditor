-- Swings like a pendulum: a hanging sign, a wrecking ball, a swinging axe.
local most = param("Angle", 30, 1, 170, 1, "How far to each side, in degrees.")
local secs = param("Seconds", 4, 0.5, 60, 0.5, "For one swing there and back.")
local from = choice("Hangs From", {"Top", "Middle", "Bottom"}, "What stays in place.")
local way = choice("Swings", {"Sideways", "Forward"})

function start(prop)
  local x1, y1, z1, x2, y2, z2 = prop:box()
  local z = from == "Top" and z2 or from == "Bottom" and z1 or (z1 + z2) / 2
  prop:pivot((x1 + x2) / 2, (y1 + y2) / 2, z)
end

function update(prop, dt)
  local a = most * math.sin(time() / secs * 2 * math.pi)
  if way == "Sideways" then prop:angle(0, a, 0) else prop:angle(a, 0, 0) end
end
