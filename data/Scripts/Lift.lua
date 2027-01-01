-- Goes up and down, waiting at each end: an elevator, a moving platform. It can go sideways too.
local how = choice("Goes", {"Up", "Forward", "Right"}, "Forward and Right are the prop's own.")
local far = param("Distance", 10, -200, 200, 1, "Metres. Below 0: the other way.")
local speed = param("Speed", 3, 0.2, 40, 0.2, "Metres a second.")
local wait = param("Wait", 3, 0, 60, 0.5, "Seconds at each end.")
local where, way, still = 0, 1, wait

function update(prop, dt)
  if still > 0 then still = still - dt return end
  local all = math.abs(far)
  where = where + way * speed * dt
  if where >= all then where, way, still = all, -1, wait
  elseif where <= 0 then where, way, still = 0, 1, wait end
  -- gently at both ends
  local t = all > 0 and where / all or 0
  t = t * t * (3 - 2 * t)
  local d = far * t
  if how == "Up" then prop:offset(0, 0, d)
  elseif how == "Forward" then prop:offset(0, d, 0)
  else prop:offset(d, 0, 0) end
end
