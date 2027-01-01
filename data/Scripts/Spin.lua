-- Turns round and round: a windmill, a sign, a wheel, a merry-go-round.
local speed = param("Speed", 45, -720, 720, 5, "Degrees a second. Below 0: the other way.")
local axis = choice("Turns", {"Flat", "Forward", "Sideways"}, "Flat: like a merry-go-round. Forward: like a car's wheel seen from the side. Sideways: like a clock.")

function update(prop, dt)
  if axis == "Flat" then prop:turn(0, 0, speed * dt)
  elseif axis == "Forward" then prop:turn(speed * dt, 0, 0)
  else prop:turn(0, speed * dt, 0) end
end
