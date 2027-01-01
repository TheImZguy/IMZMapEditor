-- Throws you, or your car, into the air when you get on it.
local up = param("Up", 20, 1, 80, 1, "How hard: metres a second.")
local forward = param("Forward", 0, -80, 80, 1, "Also the way the prop faces.")
local boom = param("Explosion", false, "With a bang.")

function touch(prop)
  local _, _, yaw = prop:rot()
  local a = math.rad(yaw)
  if player.launch(-math.sin(a) * forward, math.cos(a) * forward, up) and boom then
    prop:explode(0.3)
  end
end
