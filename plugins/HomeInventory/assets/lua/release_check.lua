local s = package.loaded["__home_inv_release"]
if type(s) ~= "table" then return "idle|0|0|0" end
local okOwner, owner = pcall(function() return tostring(L_PlayerStore:getPlayerId()) end)
if not okOwner or owner ~= s.owner then return "true|-3|0|" .. tostring(s.asked) end
if s.answered and s.code ~= 0 then
  s.done = true
elseif s.answered then
  -- Complete only after every selected pet disappears from the native store.
  local ok, pets = pcall(function() return L_PetStore:getPetList() end)
  if ok and type(pets) == "table" then
    local remaining = 0
    for _, pet in pairs(pets) do
      if type(pet) == "table" and s.ids[tostring(pet.guid or "")] then remaining = remaining + 1 end
    end
    s.count = s.asked - remaining
    s.done = remaining == 0
  end
end
if not s.done and os.time() >= (s.deadline or 0) then s.done, s.code = true, -1 end
return tostring(s.done == true) .. "|" .. tostring(s.code) .. "|" ..
       tostring(s.count) .. "|" .. tostring(s.asked)
