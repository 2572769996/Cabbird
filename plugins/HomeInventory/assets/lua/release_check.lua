local s = package.loaded["__home_inv_release"]
if type(s) ~= "table" then return "idle|0|0|0||" end
local okOwner, owner = pcall(function() return tostring(L_PlayerStore:getPlayerId()) end)
if not okOwner or owner ~= s.owner then s.done, s.code = true, -3 end
local flight = s.flight
if not s.done and flight then
  if flight.answered and flight.code == 0 then
    -- Callback success alone does not prove a pet left the native store.
    local ok, pets = pcall(function() return L_PetStore:getPetList() end)
    if ok and type(pets) == "table" then
      local present = {}
      for _, pet in pairs(pets) do
        if type(pet) == "table" then present[tostring(pet.guid or "")] = true end
      end
      local remaining = 0
      for _, text in ipairs(flight.texts) do
        if present[text] then remaining = remaining + 1
        elseif not s.confirmed[text] then
          s.confirmed[text] = true
          s.done_texts[#s.done_texts + 1] = text
          s.count = s.count + 1
        end
      end
      if remaining == 0 then
        s.next = s.next + #flight.texts
        s.flight = nil
      end
    end
  elseif flight.answered then
    if flight.code == 10557 and s.group > 1 then
      -- Retry these same pets at the smaller size; none were accepted.
      s.group = math.max(1, math.floor(s.group / 2))
    else
      s.code = flight.code
      s.next = s.next + #flight.texts
    end
    s.flight = nil
  end
  if s.flight and os.time() >= flight.started + 12 then
    s.done, s.code = true, -1
  end
end
if not s.done and not s.flight then
  if s.next > s.asked then s.done = true
  else
    local send = package.loaded["__home_inv_release_send"]
    if type(send) == "function" then send()
    else s.done, s.code = true, 10846 end
  end
end
return tostring(s.done == true) .. "|" .. tostring(s.code) .. "|" ..
       tostring(s.count) .. "|" .. tostring(s.asked) .. "||" .. table.concat(s.done_texts, ",")
