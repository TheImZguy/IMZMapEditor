-- Opens when you come near, or when you press E at it, and closes behind you.
local how = choice("Opens", {"By Itself", "With E", "By A Button"}, "By A Button: put the script Button on another prop, with the same Name.")
local moves = choice("Moves", {"Swing", "Slide Right", "Slide Up"})
local angle = param("Angle", 90, -170, 170, 5, "Swing: degrees. Below 0: the other way.")
local hinge = choice("Hinge", {"Left", "Right"})
local near = param("Near", 4, 1, 50, 0.5, "By Itself: metres from you.")
local secs = param("Seconds", 1, 0.1, 20, 0.1, "To open.")
local stay = param("Stays Open", 3, 0, 120, 0.5, "With E or a button: seconds. 0: until the next time.")
local name = choice("Name", {"A", "B", "C", "D"}, "By A Button: which one.")
local open, now, left = false, 0, 0
local wide, tall = 1, 2

function start(prop)
  local x1, y1, z1, x2, y2, z2 = prop:box()
  wide, tall = x2 - x1, z2 - z1
  if moves == "Swing" then prop:pivot(hinge == "Left" and x1 or x2, (y1 + y2) / 2, 0) end
end

local function press()
  open = not open
  left = stay
end

function use(prop) if how == "With E" then press() end end
function message(prop, what) if how == "By A Button" and what == "button " .. name then press() end end

function update(prop, dt)
  if how == "By Itself" then
    local x, y, z = prop:home()
    local px, py, pz = player.pos()
    open = (px - x) ^ 2 + (py - y) ^ 2 + (pz - z) ^ 2 < near * near
  elseif open and stay > 0 then
    left = left - dt
    if left <= 0 then open = false end
  end
  local to = open and 1 or 0
  if now == to then return end
  local step = dt / secs
  if now < to then now = math.min(to, now + step) else now = math.max(to, now - step) end
  local t = now * now * (3 - 2 * now)
  if moves == "Swing" then prop:angle(0, 0, angle * t)
  elseif moves == "Slide Right" then prop:offset(wide * t, 0, 0)
  else prop:offset(0, 0, tall * t) end
end
