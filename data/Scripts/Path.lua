-- Drives in a circle or a square on the flat: a toy train, a guard drone, a fairground car.
local shape = choice("Shape", {"Circle", "Square"})
local size = param("Size", 10, 1, 200, 1, "Metres across.")
local speed = param("Speed", 5, -60, 60, 0.5, "Metres a second.")
local face = param("Faces Ahead", true)
local gone = 0

function update(prop, dt)
  gone = gone + speed * dt
  local r = size / 2
  if shape == "Circle" then
    local a = gone / r
    prop:offset(r * math.cos(a) - r, r * math.sin(a), 0)
    if face then prop:angle(0, 0, math.deg(a)) end
    return
  end
  local d = gone % (size * 4)
  local side, on = d // size, d % size
  local x, y, yaw
  if side == 0 then x, y, yaw = 0, on, 0
  elseif side == 1 then x, y, yaw = -on, size, 90
  elseif side == 2 then x, y, yaw = -size, size - on, 180
  else x, y, yaw = -size + on, 0, 270 end
  prop:offset(x, y, 0)
  if face then
    -- turn in the last bit before each corner
    local near = math.min(size / 4, 2)
    local left = size - on
    if left < near and speed >= 0 then yaw = yaw + 90 * (1 - left / near) end
    prop:angle(0, 0, yaw)
  end
end
