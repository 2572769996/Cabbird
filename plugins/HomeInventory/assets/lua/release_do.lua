-- Use the game's UInt64 GUID objects and native encoder for the request.
local KEY = "__home_inv_release"
local s = { done = false, code = 0, count = 0, asked = 0, ids = {} }
package.loaded[KEY] = s
local owner = package.loaded["__cabbird_home_inventory_release_owner"]
local okOwner, current = pcall(function() return tostring(L_PlayerStore:getPlayerId()) end)
if not okOwner or not owner or current ~= owner then return "account-changed" end
local wanted = {}
for part in string.gmatch("SCRIPT_IDS", "[^,]+") do wanted[part] = true end
if next(wanted) == nil then return "no-ids" end
local okAll, pets = pcall(function() return L_PetStore:getPetList() end)
if not okAll or type(pets) ~= "table" then return "no-list" end
local ids = {}
for _, pet in pairs(pets) do
  if type(pet) == "table" then
    local guid = tostring(pet.guid or "")
    if wanted[guid] then
      -- Recheck mutable native restrictions immediately before submission.
      if pet.canNotRelease == true or pet.is_lock == true or
          (pet.hero_id ~= nil and tostring(pet.hero_id) ~= "0") or
          (tonumber(pet.roulette_pos) or 0) > 0 or
          (tonumber(pet.show_build_guid) or 0) > 0 or
          (tonumber(pet.work_status) or 0) == 7 then return "pet-protected" end
      ids[#ids + 1] = pet.guid
      s.ids[guid] = true
      wanted[guid] = nil
    end
  end
end
if next(wanted) ~= nil or #ids == 0 then return "not-found" end
local okManager, manager = pcall(function()
  return CS.Lens.Gameplay.Modules.Azur.AzurWorld.petMgr
end)
if not okManager or manager == nil then return "no-manager" end
s.owner = owner
s.asked = #ids
s.deadline = os.time() + 12
local ok, why = pcall(function()
  manager:ReqRemovePet(ids, function(code)
    if package.loaded[KEY] ~= s then return end
    s.code = tonumber(code) or -2
    s.answered = true
  end)
end)
if not ok then return "call-error:" .. tostring(why) end
return "asked:" .. tostring(#ids)
