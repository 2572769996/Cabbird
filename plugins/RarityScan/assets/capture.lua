local moduleName = "__cabbird_rarity_scan_capture"
local service = rawget(_G, moduleName)
if type(service) ~= "table" then service = {} end

local function globalValue(name)
  local value = rawget(_G, name)
  if value ~= nil then return value end
  local ok, result = pcall(function() return _G[name] end)
  return ok and result or nil
end

local function gameWorld()
  return CS.Lens.Gameplay.Modules.Azur.AzurWorld
end

local function entityManager()
  return CS.Lens.Gameplay.Modules.BigWorld.EntityManager
end

local function currentWorldId()
  local id = 0
  pcall(function() id = tonumber(gameWorld().Instance.CurWorldId) or 0 end)
  return id
end

local function protocolIds()
  local ok, ids = pcall(require, "proto.MsgGenCode")
  if not ok or type(ids) ~= "table" then return nil end

  local card = tonumber(ids.CSProtoCatchPetCard)
  local pet = tonumber(ids.CSProtoCatchPet)
  local over = tonumber(ids.CSProtoCatchPetPlayOver)
  if not card or not pet or not over or card <= 0 or pet <= 0 or over <= 0 or
      card % 1 ~= 0 or pet % 1 ~= 0 or over % 1 ~= 0 or
      card == pet or card == over or pet == over then
    return nil
  end
  return { card = card, pet = pet, over = over }
end

local function selectedBall(manager, nativeBall)
  local ball = tonumber(nativeBall)
  if nativeBall == nil then
    local ok, value = pcall(function() return manager:GetCurrentCatchBallId() end)
    if not ok then return nil end
    ball = tonumber(value)
  end
  if not ball or ball <= 0 or ball % 1 ~= 0 then return nil end

  local bag
  pcall(function() bag = gameWorld().BagMgr end)
  if bag and bag.getItemNumByItemId then
    local countOk, count = pcall(function() return tonumber(bag:getItemNumByItemId(ball)) end)
    if countOk and count and count <= 0 then return nil end
  end
  return ball
end

local function validHandle(handle)
  if not handle then return false end
  local ok, valid = pcall(function() return handle:IsValid() end)
  return ok and valid == true
end

local function entityData(handle)
  if not validHandle(handle) then return nil end
  local data
  pcall(function()
    local entity = handle.entity
    data = entity and entity.data or nil
  end)
  return data
end

local function positionOf(data)
  local position
  pcall(function() position = data:GetPosition() end)
  if not position then return nil end
  local x, y, z
  pcall(function()
    x, y, z = tonumber(position.x), tonumber(position.y), tonumber(position.z)
  end)
  if not x or not y or not z or x ~= x or y ~= y or z ~= z then return nil end
  return { x = x, y = y, z = z }
end

local function distanceSquared(left, right)
  local x = left.x - right.x
  local y = left.y - right.y
  local z = left.z - right.z
  return x * x + y * y + z * z
end

local function resolvePetId(data)
  local id = 0
  pcall(function() id = tonumber(data.config and data.config.petId) or 0 end)
  if id <= 0 then
    pcall(function()
      id = tonumber(data.petId) or tonumber(data.petID) or tonumber(data.kiboId) or 0
    end)
  end
  if id > 0 then return id end

  local configId = 0
  pcall(function() configId = tonumber(data.configId) or 0 end)
  if configId <= 0 then return 0 end

  local tables = CS.Azur.Gameplay.Table
  pcall(function()
    local enemy = tables.TDEnemyTable and tables.TDEnemyTable.GetData(configId, false)
    if enemy then id = tonumber(enemy.petId) or tonumber(enemy.petID) or tonumber(enemy.kiboId) or 0 end
  end)
  if id > 0 then return id end

  pcall(function()
    local pack = tables.TDEnemyPackTable and tables.TDEnemyPackTable.GetData(configId, false)
    local enemyId = pack and tonumber(pack.enemyId) or 0
    if enemyId > 0 then
      local enemy = tables.TDEnemyTable.GetData(enemyId, false)
      if enemy then id = tonumber(enemy.petId) or tonumber(enemy.petID) or tonumber(enemy.kiboId) or 0 end
    end
  end)
  return id
end

local function fieldOrGetter(data, field, getter)
  local getterOk, getterValue = pcall(function() return data[getter](data) end)
  if getterOk and getterValue ~= nil then return getterValue end
  local fieldOk, fieldValue = pcall(function() return data[field] end)
  if fieldOk then return fieldValue end
  return nil
end

local function enumNumber(value)
  if value == nil then return nil end
  local number = tonumber(value)
  if number then return number end
  local ok, converted = pcall(function() return CS.System.Convert.ToInt32(value) end)
  return ok and tonumber(converted) or nil
end

local function serverPeriod()
  local ok, period = pcall(function()
    return enumNumber(CS.Lens.Gameplay.Modules.Azur.GameTime.GetServerPeriod())
  end)
  if ok and period and period >= 0 and period % 1 == 0 then return period end
  return nil
end

local function matchesRarity(data, specialType)
  local actualType = enumNumber(fieldOrGetter(data, "SpecialTypeParam", "get_SpecialTypeParam"))
  if actualType and actualType >= 0 and actualType % 1 == 0 then
    return actualType == specialType
  end

  local flash = fieldOrGetter(data, "IsFlash", "get_IsFlash")
  local colorful = fieldOrGetter(data, "ColorfulId", "get_ColorfulId")
  local star = fieldOrGetter(data, "SpecialValue", "get_SpecialValue")
  if flash == nil or colorful == nil or star == nil then return false end
  local hasFlash = flash == true or (tonumber(flash) or 0) > 0
  local hasColor = (tonumber(colorful) or 0) > 0
  local hasStar = (tonumber(star) or 0) > 0

  if specialType == 0 then return not hasFlash and not hasColor and not hasStar end
  if specialType == 1 then return hasColor end
  if specialType == 2 then return hasFlash end
  if specialType == 3 then return hasFlash and hasColor end
  if specialType == 4 then return hasStar end
  if specialType == 5 then return hasFlash and hasStar end
  return false
end

local function exactUuid(data)
  local text
  pcall(function() text = tostring(data.UUID) end)
  if not text or text == "nil" then return nil end
  local value = tonumber(text)
  if not value or value <= 0 or (math.type and math.type(value) ~= "integer") or tostring(value) ~= text then
    return nil
  end
  return value, text
end

local function allMonsters()
  local em = entityManager()
  local list
  pcall(function() list = em.GetAllMonsters() end)
  if list then return list end
  pcall(function() list = em.GetAllEntities() end)
  return list
end

local function findTarget(cap)
  local list = allMonsters()
  local count = list and tonumber(list.Count) or nil
  if not count or count < 0 or count > 100000 then
    cap.search = "monster_list_unavailable"
    return nil
  end

  local best, bestDistance
  local valid, positioned, near, pets, rarities, uuids = 0, 0, 0, 0, 0, 0
  local nearest, nearestXZ = math.huge, math.huge
  for index = 0, count - 1 do
    local handle
    pcall(function() handle = list[index] end)
    local data = entityData(handle)
    if data then
      valid = valid + 1
      local position = positionOf(data)
      if position then
        positioned = positioned + 1
        local distance = distanceSquared(position, cap.position)
        if distance <= 625 then near = near + 1 end
        if resolvePetId(data) == cap.petId then
          pets = pets + 1
          nearest = math.min(nearest, math.sqrt(distance))
          local dx, dz = position.x - cap.position.x, position.z - cap.position.z
          nearestXZ = math.min(nearestXZ, math.sqrt(dx * dx + dz * dz))
          if matchesRarity(data, cap.specialType) then rarities = rarities + 1 end
          if exactUuid(data) then uuids = uuids + 1 end
        end
        if distance <= 625 and distance < (bestDistance or math.huge) and
            resolvePetId(data) == cap.petId and matchesRarity(data, cap.specialType) then
          local uuid, uuidText = exactUuid(data)
          local entityId = tonumber(data.entityId)
          if uuid and entityId and entityId > 0 then
            bestDistance = distance
            best = { entityId = entityId, uuid = uuid, uuidText = uuidText }
          end
        end
      end
    end
  end
  cap.search = string.format("list=%d valid=%d pos=%d near=%d pet=%d rarity=%d uuid=%d dist=%.1f xz=%.1f",
      count, valid, positioned, near, pets, rarities, uuids, nearest, nearestXZ)
  return best
end

function service.inspect()
  local cap = service.active
  if not cap then return "no_target" end
  findTarget(cap)
  local samples = {}
  local list = allMonsters()
  local count = list and tonumber(list.Count) or 0
  for index = 0, math.min(count, 8) - 1 do
    local handle
    pcall(function() handle = list[index] end)
    local data = entityData(handle)
    local position = data and positionOf(data)
    if position then
      local configId, rawPet, basePet = 0, 0, 0
      pcall(function() configId = tonumber(data.configId) or 0 end)
      pcall(function() rawPet = tonumber(data.config.petId) or 0 end)
      pcall(function() basePet = tonumber(data.config:GetBasePetId()) or 0 end)
      local rarity = enumNumber(fieldOrGetter(data, "SpecialTypeParam", "get_SpecialTypeParam"))
      samples[#samples + 1] = string.format("entity=%s config=%d rawpet=%d basepet=%d pet=%d rarity=%s xyz=%.1f,%.1f,%.1f",
          tostring(data.entityId), configId, rawPet, basePet, resolvePetId(data), tostring(rarity),
          position.x, position.y, position.z)
    end
  end
  return string.format("target=%d rarity=%d xyz=%.1f,%.1f,%.1f %s [%s]",
      cap.petId, cap.specialType, cap.position.x, cap.position.y, cap.position.z,
      cap.search, table.concat(samples, "; "))
end

local function liveTarget(cap)
  if currentWorldId() ~= cap.worldId then return nil end
  local em = entityManager()
  local handle
  pcall(function() handle = em.GetEntity(cap.entityId) end)
  local data = entityData(handle)
  if not data or resolvePetId(data) ~= cap.petId or not matchesRarity(data, cap.specialType) then return nil end
  local uuid, uuidText = exactUuid(data)
  if uuidText ~= cap.uuidText then return nil end
  local position = positionOf(data)
  if not position or distanceSquared(position, cap.position) > 625 then return nil end
  return data, position
end

local function send(id, payload, callback)
  local net = globalValue("L_Net")
  if not net or not net.sendMessage then return false end
  local ok = pcall(function()
    net:sendMessage(id, payload, function(response, code)
      pcall(callback, response, code)
    end, nil, { isMask = false })
  end)
  return ok
end

local function reservationKey(cap, response, code)
  if tonumber(code) ~= 0 or type(response) ~= "table" or
      tostring(response.client_param) ~= cap.uuidText or
      tonumber(response.item_id) ~= cap.ball or response.is_create ~= true then
    return nil
  end
  local key = tonumber(response.catch_key)
  if key and key > 0 and key <= 4294967295 and key % 1 == 0 then return key end
  return nil
end

local function finishRefund(cap, key)
  cap.stage = "refund"
  local ok = send(cap.ids.card, {
    client_param = cap.uuid,
    item_id = cap.ball,
    is_create = false,
    catch_key = key,
  }, function(response, code)
    if cap.stage ~= "refund" and cap.stage ~= "refund_expired" then return end
    if tonumber(code) ~= 0 or type(response) ~= "table" or
        tonumber(response.catch_key) ~= key or response.is_create ~= false then
      cap.error = "card_refund_failed"
    end
    cap.stage = "failed"
  end)
  if not ok then
    cap.error = "card_refund_failed"
    cap.stage = "failed"
  end
end

local function finishTransaction(cap)
  cap.stage = "over"
  local period = serverPeriod() or cap.period
  local ok = send(cap.ids.over, { tar_id = cap.uuid, day_weather = period }, function(response, code)
    if cap.stage ~= "over" and cap.stage ~= "over_expired" then return end
    if tonumber(code) ~= 0 or type(response) ~= "table" or tostring(response.tar_id) ~= cap.uuidText then
      cap.error = "settlement_rejected"
      cap.stage = "failed"
    elseif cap.captureSuccess then
      cap.stage = "done"
    else
      cap.error = cap.error or "capture_failed"
      cap.stage = "failed"
    end
  end)
  if not ok then
    cap.error = cap.error or "settlement_rejected"
    cap.stage = "failed"
  end
end

local function requestCapture(cap)
  local data, position = liveTarget(cap)
  if not data then
    cap.error = "target_changed"
    finishRefund(cap, cap.key)
    return
  end

  local period = serverPeriod()
  if period == nil then
    cap.error = "capture_rejected"
    finishRefund(cap, cap.key)
    return
  end
  cap.period = period
  cap.stage = "pet"
  local ok = send(cap.ids.pet, {
    tar_id = cap.uuid,
    item_id = cap.ball,
    catch_key = cap.key,
    day_weather = period,
    position = { x = position.x, y = position.y, z = position.z },
  }, function(response, code)
    if cap.stage ~= "pet" and cap.stage ~= "pet_expired" then return end
    local valid = tonumber(code) == 0 and type(response) == "table" and
        tostring(response.tar_id) == cap.uuidText and type(response.success) == "boolean" and
        (not response.success or (response.guid ~= nil and tostring(response.guid) ~= "0"))
    local success = valid and response.success == true
    cap.captureSuccess = success
    if not success and not cap.error then cap.error = valid and "capture_failed" or "capture_rejected" end
    finishTransaction(cap)
  end)
  if not ok then
    cap.error = "capture_rejected"
    finishTransaction(cap)
  end
end

function service.preflight(nativeBall)
  local ids = protocolIds()
  if not ids then return "failed|protocol_unavailable" end
  local manager
  pcall(function() manager = gameWorld().PetCatchManagerMgr end)
  if not manager then return "failed|manager_unavailable" end
  local ball = selectedBall(manager, nativeBall)
  if not ball then return "failed|no_card" end
  if serverPeriod() == nil then return "failed|capture_rejected" end
  service.prepared = { ids = ids, manager = manager, ball = ball }
  return "ok"
end

function service.begin(token, petId, specialType, worldId, x, y, z, nativeBall)
  local active = service.active
  if active and active.stage ~= "done" and active.stage ~= "failed" and active.stage ~= "over_expired" then
    if active.token == token then return "waiting" end
    return "failed|busy"
  end
  if currentWorldId() ~= worldId then return "failed|world_changed" end

  local refreshed = service.preflight(nativeBall)
  if refreshed ~= "ok" then return refreshed end
  local prepared = service.prepared
  service.active = {
    token = token,
    petId = petId,
    specialType = specialType,
    worldId = worldId,
    position = { x = x, y = y, z = z },
    ids = prepared.ids,
    manager = prepared.manager,
    ball = prepared.ball,
    stage = "waiting",
  }
  return "waiting"
end

function service.poll(token)
  local cap = service.active
  if not cap or cap.token ~= token then return "missing" end
  if cap.stage == "waiting" then
    if currentWorldId() ~= cap.worldId then
      cap.error = "world_changed"
      cap.stage = "failed"
    else
      local target = findTarget(cap)
      if target then
        cap.entityId = target.entityId
        cap.uuid = target.uuid
        cap.uuidText = target.uuidText
        cap.stage = "card"
        local ok = send(cap.ids.card, {
          client_param = cap.uuid,
          item_id = cap.ball,
          is_create = true,
        }, function(response, code)
          local key = reservationKey(cap, response, code)
          if cap.stage == "card_expired" then
            if key then finishRefund(cap, key)
            else cap.stage = "failed" end
            return
          end
          if cap.stage ~= "card" then return end
          if not key then
            cap.error = "card_rejected"
            cap.stage = "failed"
            return
          end
          cap.key = key
          requestCapture(cap)
        end)
        if not ok then
          cap.error = "card_rejected"
          cap.stage = "failed"
        end
      end
    end
  end

  if cap.stage == "done" then return "done|success" end
  if cap.stage == "failed" then return "failed|" .. tostring(cap.error or "capture_failed") end
  if cap.stage == "card_expired" or cap.stage == "pet_expired" or cap.stage == "refund_expired" then
    return "pending|timeout"
  end
  if cap.stage == "over_expired" then return "failed|settlement_timeout" end
  return cap.stage
end

function service.timeout(token)
  local cap = service.active
  if not cap or cap.token ~= token then return "failed|missing" end
  if cap.stage == "waiting" then
    cap.stage = "failed"
    cap.error = "target_not_found"
    return "failed|target_not_found"
  end
  if cap.stage == "card" then
    cap.stage = "card_expired"
    cap.error = "timeout"
    return "pending|timeout"
  end
  if cap.stage == "pet" then
    cap.stage = "pet_expired"
    cap.error = "timeout"
    return "pending|timeout"
  end
  if cap.stage == "refund" then
    cap.stage = "refund_expired"
    cap.error = "timeout"
    return "pending|timeout"
  end
  if cap.stage == "over" then
    cap.stage = "over_expired"
    cap.error = "settlement_timeout"
    return "failed|settlement_timeout"
  end
  return "pending|timeout"
end

function service.expire(token)
  local cap = service.active
  if not cap or cap.token ~= token then return "failed|missing" end
  if cap.stage == "done" then return "done|success" end
  if cap.stage == "failed" then return "failed|" .. tostring(cap.error or "capture_failed") end
  service.active = nil
  return "failed|settlement_timeout"
end

rawset(_G, moduleName, service)
return "ready"
