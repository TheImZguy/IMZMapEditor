-- Burns, smokes or throws sparks.
local what = choice("What", {"fire", "torch", "flare", "sparkler", "sparks", "electric", "smoke", "dust"})
local size = param("Size", 1, 0.1, 10, 0.1)
local glow = param("Light", true, "Fire lights up what's around it.")

function start(prop) prop:effect(what, size) end

function update(prop, dt)
  if glow and (what == "fire" or what == "torch" or what == "flare") then
    local n = time() * 9
    prop:light(255, 140, 40, 8 + 6 * size, 150 * (0.8 + 0.2 * math.sin(n) * math.sin(n * 1.7)))
  end
end
