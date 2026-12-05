-- Keep native UInt64 GUID values; send at most ten pets in each request.
local KEY = "__home_inv_release"
local SEND = "__home_inv_release_send"
package.loaded[SEND] = nil
local s = { done = false, code = 0, count = 0, asked = 0, next = 1,
            group = 10, texts = {}, done_texts = {}, confirmed = {} }
package.loaded[KEY] = s
local owner = package.loaded["__cabbird_home_inventory_release_owner"]
local function currentOwner()
  local ok, current = pcall(function() return tostring(L_PlayerStore:getPlayerId()) end)
  return ok and owner ~= nil and current == owner
end
if not currentOwner() then return "account-changed" end
local function protected(pet)
  return pet.canNotRelease == true or pet.is_lock == true or
      (pet.hero_id ~= nil and tostring(pet.hero_id) ~= "0") or
      (tonumber(pet.roulette_pos) or 0) > 0 or
      (tostring(pet.show_build_guid or "0") ~= "0") or
      (tonumber(pet.work_status) or 0) == 7
end
local wanted = {}
for part in string.gmatch("SCRIPT_IDS", "[^,]+") do wanted[part] = true end
if next(wanted) == nil then return "no-ids" end
local okAll, pets = pcall(function() return L_PetStore:getPetList() end)
if not okAll or type(pets) ~= "table" then return "no-list" end
for _, pet in pairs(pets) do
  if type(pet) == "table" then
    local guid = tostring(pet.guid or "")
    if wanted[guid] then
      if protected(pet) then return "pet-protected" end
      s.texts[#s.texts + 1] = guid
      wanted[guid] = nil
    end
  end
end
if next(wanted) ~= nil or #s.texts == 0 then return "not-found" end
local okManager, manager = pcall(function()
  return CS.Lens.Gameplay.Modules.Azur.AzurWorld.petMgr
end)
if not okManager or manager == nil then return "no-manager" end
s.owner = owner
s.asked = #s.texts
package.loaded[SEND] = function()
  if package.loaded[KEY] ~= s or s.done or s.flight then return end
  if not currentOwner() then s.done, s.code = true, -3; return end
  -- Restrictions can change while earlier groups await their receipts.
  local ok, list = pcall(function() return L_PetStore:getPetList() end)
  if not ok or type(list) ~= "table" then s.done, s.code = true, 10846; return end
  local found = {}
  for _, pet in pairs(list) do
    if type(pet) == "table" then found[tostring(pet.guid or "")] = pet end
  end
  local group, texts = {}, {}
  for index = s.next, math.min(s.next + s.group - 1, s.asked) do
    local text = s.texts[index]
    local pet = found[text]
    if not pet then s.done, s.code = true, 10811; return end
    if protected(pet) then s.done, s.code = true, 10979; return end
    group[#group + 1], texts[#texts + 1] = pet.guid, text
  end
  local flight = { texts = texts, started = os.time() }
  -- Install the flight before calling the manager: callbacks can be synchronous.
  s.flight = flight
  local sent = pcall(function()
    manager:ReqRemovePet(group, function(code)
      if package.loaded[KEY] ~= s or s.flight ~= flight or flight.answered then return end
      flight.code = tonumber(code) or -2
      flight.answered = true
    end)
  end)
  if not sent then s.done, s.code = true, 10846 end
end
package.loaded[SEND]()
return "asked:" .. tostring(s.asked)
