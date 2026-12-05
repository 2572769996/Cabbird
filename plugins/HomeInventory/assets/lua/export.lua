local function json_str(s)
  s = tostring(s or "")
  s = s:gsub("\\", "\\\\"):gsub('"', '\\"'):gsub("\r", "\\r"):gsub("\n", "\\n"):gsub("\t", "\\t")
  s = s:gsub("[%z\1-\31]", function(c) return string.format("\\u%04x", string.byte(c)) end)
  return '"' .. s .. '"'
end

local function json_val(v, depth)
  depth = depth or 0
  if depth > 4 then return "null" end
  local tv = type(v)
  if tv == "nil" then return "null"
  elseif tv == "boolean" then return v and "true" or "false"
  elseif tv == "number" then
    if v ~= v or v == math.huge or v == -math.huge then return "0" end
    if math.floor(v) == v and math.abs(v) < 9e15 then return string.format("%d", v) end
    return tostring(v)
  elseif tv == "string" then return json_str(v)
  elseif tv == "table" then
    local n, is_arr = 0, true
    for k in pairs(v) do
      n = n + 1
      if type(k) ~= "number" or k < 1 or math.floor(k) ~= k then is_arr = false end
    end
    if is_arr and n > 0 then
      for i = 1, n do if v[i] == nil then is_arr = false; break end end
    end
    local parts = {}
    if is_arr then
      for i = 1, n do parts[#parts + 1] = json_val(v[i], depth + 1) end
      return "[" .. table.concat(parts, ",") .. "]"
    else
      local ks = {}
      for k in pairs(v) do
        if type(v[k]) ~= "function" and type(v[k]) ~= "userdata" then ks[#ks + 1] = k end
      end
      table.sort(ks, function(a, b) return tostring(a) < tostring(b) end)
      for i = 1, #ks do
        local k = ks[i]
        parts[#parts + 1] = json_str(tostring(k)) .. ":" .. json_val(v[k], depth + 1)
      end
      return "{" .. table.concat(parts, ",") .. "}"
    end
  end
  return json_str(tostring(v))
end

local commonTpl = nil
if type(L_GameTpl) == "table" then
  local ok, t = pcall(function() return L_GameTpl:getCommonItemTpl() end)
  if ok then commonTpl = t end
end

local function lookup_item_meta(id)
  local name, bagType, itemType, rarity = "", 0, 0, 0
  if commonTpl then
    local ok, row = pcall(function() return commonTpl:getTplById(id) end)
    if ok and row then
      local ok1, n = pcall(function() return commonTpl:getName(row) end)
      if ok1 and type(n) == "string" then name = n end
      local ok2, bt = pcall(function() return commonTpl:getBagType(row) end)
      if ok2 and type(bt) == "number" then bagType = bt end
      local ok3, it = pcall(function() return commonTpl:getType(row) end)
      if ok3 and type(it) == "number" then itemType = it end
      local ok4, r = pcall(function() return commonTpl:getRarity(row) end)
      if ok4 and type(r) == "number" then rarity = r end
    end
  end
  return name, bagType, itemType, rarity
end

local by_id = {}
local function add_item(id, count, source)
  id = tonumber(id) or 0
  count = tonumber(count) or 0
  if id <= 0 or count <= 0 then return end
  local rec = by_id[id]
  if not rec then
    local name, bagType, itemType, rarity = lookup_item_meta(id)
    rec = {
      id = id,
      name = name,
      count = 0,
      bag_count = 0,
      seed_warehouse_count = 0,
      bag_type = bagType,
      item_type = itemType,
      rarity = rarity
    }
    by_id[id] = rec
  end
  rec.count = rec.count + count
  if source == "bag" then
    rec.bag_count = rec.bag_count + count
  elseif source == "seed_warehouse" then
    rec.seed_warehouse_count = rec.seed_warehouse_count + count
  end
end

-- 1. 读取普通背包 (C_BagMgr)
if C_BagMgr ~= nil then
  local okDict, dict = pcall(function() return C_BagMgr:getAllItem() end)
  if okDict and dict ~= nil then
    local okEnum, e = pcall(function() return dict:GetEnumerator() end)
    if okEnum and e ~= nil then
      while e:MoveNext() do
        local kv = e.Current
        local id = kv.Key
        local okNum, num = pcall(function() return C_BagMgr:getItemNumByItemId(id) end)
        if not okNum or type(num) ~= "number" then
          local okNum2, num2 = pcall(function() return C_BagMgr:getItemNum(id) end)
          num = (okNum2 and type(num2) == "number") and num2 or 0
        end
        if num > 0 then
          add_item(id, num, "bag")
        end
      end
      pcall(function() e:Dispose() end)
    end
  end
end

-- 2. 读取耕作小屋种子仓库 (HomeStore.GetBuildDatas -> HomeBuildData.auto.seeds)
local seed_warehouse = {}
local seed_by_id = {}
local function read_common_item(ci)
  if ci == nil then return 0, 0 end
  local id, num = 0, 0
  for _, k in ipairs({ "itemId", "itemid", "item_id", "id", "configId", "config_id" }) do
    local ok, v = pcall(function() return ci[k] end)
    if ok and type(v) == "number" and v > 0 then id = v; break end
  end
  for _, k in ipairs({ "itemNum", "itemnum", "item_num", "num", "count", "itemCount" }) do
    local ok, v = pcall(function() return ci[k] end)
    if ok and type(v) == "number" and v > 0 then num = v; break end
  end
  return id, num
end

if type(L_HomeStore) == "table" then
  local okCs, cs = pcall(function() return L_HomeStore:getCsHomeStore() end)
  if okCs and cs ~= nil then
    local okBuilds, dict = pcall(function() return cs:GetBuildDatas() end)
    if okBuilds and dict ~= nil then
      local okEnum, e = pcall(function() return dict:GetEnumerator() end)
      if okEnum and e ~= nil then
        while e:MoveNext() do
          local b = e.Current.Value
          local okAuto, auto = pcall(function() return b.auto end)
          if okAuto and auto ~= nil then
            local okSeeds, seeds = pcall(function() return auto.seeds end)
            if okSeeds and seeds ~= nil then
              local okCnt, cnt = pcall(function() return seeds.Count end)
              if okCnt and type(cnt) == "number" and cnt > 0 then
                for i = 0, cnt - 1 do
                  local okItem, ci = pcall(function() return seeds[i] end)
                  if okItem and ci ~= nil then
                    local sid, snum = read_common_item(ci)
                    if sid > 0 and snum > 0 then
                      add_item(sid, snum, "seed_warehouse")
                      seed_by_id[sid] = (seed_by_id[sid] or 0) + snum
                    end
                  end
                end
              end
            end
          end
        end
        pcall(function() e:Dispose() end)
      end
    end
  end
end

local items = {}
for _, rec in pairs(by_id) do items[#items + 1] = rec end
table.sort(items, function(a, b) return a.id < b.id end)

for sid, snum in pairs(seed_by_id) do
  local name, bagType, itemType, rarity = lookup_item_meta(sid)
  seed_warehouse[#seed_warehouse + 1] = {
    id = sid,
    name = name,
    count = snum,
    bag_type = bagType,
    item_type = itemType,
    rarity = rarity
  }
end
table.sort(seed_warehouse, function(a, b) return a.id < b.id end)

-- 3. 读取家园建筑库存
local buildings = {}
if type(L_HomeStore) == "table" and type(L_HomeStore.data) == "table" and type(L_HomeStore.data.buildingBag) == "table" then
  for bid, bdata in pairs(L_HomeStore.data.buildingBag) do
    local id = tonumber(bdata.build_id or bid) or 0
    local total = tonumber(bdata.total_num) or 0
    local used = tonumber(bdata.used_num) or 0
    if id > 0 and (total > 0 or used > 0) then
      buildings[#buildings + 1] = {
        id = id,
        total = total,
        used = used,
        available = math.max(0, total - used)
      }
    end
  end
end
table.sort(buildings, function(a, b) return a.id < b.id end)

local player_uid, player_name, player_lv, home_lv = "", "", 0, 0
if type(L_PlayerStore) == "table" then
  local okU, u = pcall(function() return L_PlayerStore:getPlayerId() end)
  if okU and u ~= nil and tostring(u) ~= "0" then
    player_uid = tostring(u)
    if type(L_PlayerManager) == "table" and type(L_PlayerManager.EncodePlayerUid) == "function" then
      local okE, eu = pcall(function() return L_PlayerManager:EncodePlayerUid(u) end)
      if (not okE or eu == nil or tostring(eu) == "0" or tostring(eu) == "") then
        okE, eu = pcall(function() return L_PlayerManager:EncodePlayerUid() end)
      end
      if okE and eu ~= nil and tostring(eu) ~= "0" and tostring(eu) ~= "" then
        player_uid = tostring(eu)
      end
    end
  end
  local okN, n = pcall(function() return L_PlayerStore:getPlayerName() end)
  if okN and type(n) == "string" then player_name = n end
  local okL, lv = pcall(function() return L_PlayerStore:getLv() end)
  if okL and type(lv) == "number" then player_lv = math.floor(lv) end
  local okB, bi = pcall(function() return L_PlayerStore:getPlayerBaseInfo() end)
  if okB and type(bi) == "table" and type(bi.home_lv) == "number" then home_lv = math.floor(bi.home_lv) end
end

local out = {}
out[#out + 1] = "{"
out[#out + 1] = '  "schema": 2,'
out[#out + 1] = '  "player_uid": ' .. json_str(player_uid) .. ','
out[#out + 1] = '  "player_name": ' .. json_str(player_name) .. ','
out[#out + 1] = '  "player_lv": ' .. player_lv .. ','
out[#out + 1] = '  "home_lv": ' .. home_lv .. ','
out[#out + 1] = '  "item_count": ' .. #items .. ','
out[#out + 1] = '  "seed_warehouse_count": ' .. #seed_warehouse .. ','
out[#out + 1] = '  "home_building_count": ' .. #buildings .. ','
out[#out + 1] = '  "items": ['
for i = 1, #items do
  local it = items[i]
  local comma = (i < #items) and "," or ""
  out[#out + 1] = string.format(
    '    {"id": %d, "name": %s, "count": %d, "bag_count": %d, "seed_warehouse_count": %d, "bag_type": %d, "item_type": %d, "rarity": %d}%s',
    it.id, json_str(it.name), it.count, it.bag_count, it.seed_warehouse_count, it.bag_type, it.item_type, it.rarity, comma
  )
end
out[#out + 1] = "  ],"
out[#out + 1] = '  "seed_warehouse": ['
for i = 1, #seed_warehouse do
  local sw = seed_warehouse[i]
  local comma = (i < #seed_warehouse) and "," or ""
  out[#out + 1] = string.format(
    '    {"id": %d, "name": %s, "count": %d, "bag_type": %d, "item_type": %d, "rarity": %d}%s',
    sw.id, json_str(sw.name), sw.count, sw.bag_type, sw.item_type, sw.rarity, comma
  )
end
out[#out + 1] = "  ],"
out[#out + 1] = '  "home_buildings": ['
for i = 1, #buildings do
  local b = buildings[i]
  local comma = (i < #buildings) and "," or ""
  out[#out + 1] = string.format(
    '    {"id": %d, "total": %d, "used": %d, "available": %d}%s',
    b.id, b.total, b.used, b.available, comma
  )
end
out[#out + 1] = "  ]"
out[#out + 1] = "}"

return table.concat(out, "\n") .. "\n"
