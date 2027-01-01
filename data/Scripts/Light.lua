-- Gives light: steady, blinking, or like a fire.
local how = choice("How", {"Steady", "Blink", "Fire", "Police"})
local red = param("Red", 255, 0, 255, 5)
local green = param("Green", 200, 0, 255, 5)
local blue = param("Blue", 120, 0, 255, 5)
local range = param("Range", 15, 1, 100, 1, "Metres.")
local power = param("Power", 250, 5, 1000, 5)
local secs = param("Seconds", 1, 0.1, 10, 0.1, "Blink and Police: how long one turn takes.")

function update(prop, dt)
  local t = time() / secs % 1
  if how == "Blink" and t > 0.5 then return end
  if how == "Police" then
    if t < 0.5 then prop:light(255, 0, 0, range, power) else prop:light(0, 40, 255, range, power) end
    return
  end
  local p = power
  if how == "Fire" then
    local n = time() * 9
    p = power * (0.75 + 0.15 * math.sin(n) + 0.1 * math.sin(n * 2.3))
  end
  prop:light(red, green, blue, range, p)
end
