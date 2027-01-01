-- Floats on the water and rocks with the waves: a raft, a boat, a buoy, a whole harbour.
local deep = param("Height", 0, -10, 10, 0.1, "Higher or lower in the water, in metres.")
local rock = param("Rocking", 3, 0, 20, 0.5, "Degrees.")
local secs = param("Seconds", 5, 1, 30, 0.5, "For one rock there and back.")
local z

function update(prop, dt)
  local x, y = prop:home()
  local w = water(x, y)
  if not w then return end
  z = z and z + (w - z) * math.min(1, dt * 2) or w
  prop:set_pos(x, y, z + deep)
  local t = time() / secs * 2 * math.pi
  prop:angle(rock * math.sin(t), rock * 0.7 * math.sin(t * 0.8 + 1), 0)
end
