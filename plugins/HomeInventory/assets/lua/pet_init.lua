package.loaded["__home_inv_ctx"] = nil
local okOwner, owner = pcall(function() return tostring(L_PlayerStore:getPlayerId()) end)
if not okOwner or owner == "" or owner == "0" then return "no-player" end
-- 先建立 建筑GUID -> {build_id, block_id}、奇波GUID -> 驻扎建筑、以及 牧场(HomeRanchDataDic) 映射
local build_info = {}
local pet_to_build = {}
local used_build_ids = {}
local ranchs_list = {}
local pet_to_ranch = {}
local home_hub_guids = {}
local home_hub_set = {}
local home_stationed_count = 0
local home_stationed_limit = 0
local home_labor_base = 0
local home_labor_limit = 0
local pasture_base = 0
local pasture_limit = 0
if type(L_HomeStore) == "table" then
  local okCur, curNum = pcall(function() return L_HomeStore:getCurPetStationedNum() end)
  if okCur and type(curNum) == "number" then home_stationed_count = curNum end
  local okMax, maxNum = pcall(function() return L_HomeStore:getUnlockedPetStationedNum() end)
  if okMax and type(maxNum) == "number" then home_stationed_limit = maxNum end
  -- getUnlockedPetStationedNum 读的 unlockedPetStationedNum 常年是 0，
  -- 真正的上限在家园等级配表 TDHomeLevel.worker_max / pasture_woker_max 里。
  -- 唯一能拿到的入口是 UI 工具：按 (1, 当前等级) 取等级对比数据，
  -- OldValue = 1 级初始值，LatestValue = 当前等级值。
  local lv = 0
  local okBi, bi = pcall(function() return L_PlayerStore:getPlayerBaseInfo() end)
  if okBi and type(bi) == "table" and type(bi.home_lv) == "number" then lv = math.floor(bi.home_lv) end
  local okU, U = pcall(function() return CS.Lens.Gameplay.UI.HomeLevelUtil end)
  if okU and U ~= nil then
    local okC, list = pcall(function() return U.CalculateScrollRendererCount(1, math.max(lv, 2)) end)
    if okC and list ~= nil then
      local cnt = 0
      pcall(function() cnt = list.Count end)
      if type(cnt) == "number" then
        for ci = 0, cnt - 1 do
          local item = list[ci]
          if item ~= nil then
            local pt, ov, nv = "", 0, 0
            pcall(function() pt = tostring(item.PropertyType) end)
            pcall(function() ov = tonumber(item.OldValue) or 0 end)
            pcall(function() nv = tonumber(item.LatestValue) or 0 end)
            if pt:find("^WorkerMax") then
              home_labor_base = ov
              home_labor_limit = (lv <= 1) and ov or nv
            elseif pt:find("PastureWokerMax") then
              pasture_base = ov
              pasture_limit = (lv <= 1) and ov or nv
            end
          end
        end
      end
    end
  end
  if home_labor_limit > 0 then home_stationed_limit = home_labor_limit end
  local okHub, hubList = pcall(function() return L_HomeStore:getHomeHubStationedPetGuidList() end)
  if okHub and hubList ~= nil then
    if type(hubList) == "table" then
      for _, hg in pairs(hubList) do
        local s = tostring(hg)
        if s ~= "0" and not home_hub_set[s] then home_hub_set[s] = true; home_hub_guids[#home_hub_guids + 1] = s end
      end
    else
      local okC, cnt = pcall(function() return hubList.Count end)
      if okC and type(cnt) == "number" and cnt > 0 then
        for hi = 0, cnt - 1 do
          local okI, hg = pcall(function() return hubList[hi] end)
          if okI and hg ~= nil and tostring(hg) ~= "0" then
            local s = tostring(hg)
            if not home_hub_set[s] then home_hub_set[s] = true; home_hub_guids[#home_hub_guids + 1] = s end
          end
        end
      end
    end
  end
  local okCs, cs = pcall(function() return L_HomeStore:getCsHomeStore() end)
  if okCs and cs ~= nil then
    local okB, dict = pcall(function() return cs:GetBuildDatas() end)
    if okB and dict ~= nil then
      local okE, e = pcall(function() return dict:GetEnumerator() end)
      if okE and e ~= nil then
        while e:MoveNext() do
          local b = e.Current.Value
          local gid, bid, blk = "0", 0, 0
          pcall(function() gid = tostring(b.guid or "0") end)
          pcall(function() bid = tonumber(b.buildId) or 0 end)
          pcall(function() blk = tonumber(b.blockId) or 0 end)
          if gid ~= "0" and gid ~= "" then
            local info = { build_guid = gid, build_id = bid, block_id = blk }
            build_info[gid] = info
            if bid > 0 then used_build_ids[bid] = true end
            local okP, pg = pcall(function() return b.petGuid end)
            if okP and pg ~= nil and tostring(pg) ~= "0" then pet_to_build[tostring(pg)] = info end
            local okS, sl = pcall(function() return b.stationedPetGuidList end)
            if okS and sl ~= nil then
              local okC, cnt = pcall(function() return sl.Count end)
              if okC and type(cnt) == "number" and cnt > 0 then
                for si = 0, cnt - 1 do
                  local okI, spg = pcall(function() return sl[si] end)
                  if okI and spg ~= nil and tostring(spg) ~= "0" then pet_to_build[tostring(spg)] = info end
                end
              end
            end
          end
        end
        pcall(function() e:Dispose() end)
      end
    end
    -- 读取牧场数据 (HomeRanchDataDic)
    local okR, rdict = pcall(function() return cs.HomeRanchDataDic end)
    if okR and rdict ~= nil then
      local okRE, re = pcall(function() return rdict:GetEnumerator() end)
      if okRE and re ~= nil then
        while re:MoveNext() do
          local rkv = re.Current
          local rd = rkv.Value
          local blk = tonumber(rkv.Key) or 0
          local rlv = 0
          pcall(function() rlv = tonumber(rd.lv) or 0 end)
          local hguid = "0"
          local okH, hg = pcall(function() return rd.harvestPetGuid end)
          if okH and hg ~= nil and tostring(hg) ~= "0" then
            hguid = tostring(hg)
            pet_to_ranch[hguid] = { block_id = blk, role = "harvest", slot = 0 }
          end
          local ppets = {}
          local okPP, ppdict = pcall(function() return rd.productPets end)
          if okPP and ppdict ~= nil then
            local okPE, pe = pcall(function() return ppdict:GetEnumerator() end)
            if okPE and pe ~= nil then
              while pe:MoveNext() do
                local pkv = pe.Current
                local slot = tonumber(pkv.Key) or 0
                local pinfo = pkv.Value
                local pguid = "0"
                for _, fk in ipairs({ "petGuid", "pet_guid", "guid", "PetGuid" }) do
                  local okG, gv = pcall(function() return pinfo[fk] end)
                  if okG and gv ~= nil and tostring(gv) ~= "0" then pguid = tostring(gv); break end
                end
                if pguid ~= "0" then
                  ppets[#ppets + 1] = { slot = slot, pet_guid = pguid }
                  pet_to_ranch[pguid] = { block_id = blk, role = "product", slot = slot }
                end
              end
              pcall(function() pe:Dispose() end)
            end
          end
          table.sort(ppets, function(a, b) return a.slot < b.slot end)
          ranchs_list[#ranchs_list + 1] = { block_id = blk, lv = rlv, harvest_pet_guid = hguid, product_pets = ppets }
        end
        pcall(function() re:Dispose() end)
      end
    end
  end
end
table.sort(ranchs_list, function(a, b) return a.block_id < b.block_id end)

local box_count = 0
local box_limit = 30
local box_names = {}
local box_used = {}
local egg_count = 0
local pets = {}
local species_map = {}

if type(L_PetStore) == "table" then
  if type(L_PetStore.data) == "table" then
    box_count = tonumber(L_PetStore.data.petBoxNum) or 0
    box_limit = tonumber(L_PetStore.data.petBoxLimit) or 30
    if type(L_PetStore.data.petEggList) == "table" then
      for _ in pairs(L_PetStore.data.petEggList) do egg_count = egg_count + 1 end
    end
  end

  local custom_names = (type(L_PetStore.data) == "table" and type(L_PetStore.data.petBoxCustomNameList) == "table") and L_PetStore.data.petBoxCustomNameList or nil
  for bi = 1, box_count do
    local bname = nil
    if custom_names then
      local cn = custom_names[bi] or custom_names[tostring(bi)]
      if type(cn) == "string" and #cn > 0 then bname = cn end
    end
    if not bname then
      local okC, cn = pcall(function() return L_PetStore:getPetBoxCustomName(bi) end)
      if okC and type(cn) == "string" and #cn > 0 then bname = cn end
    end
    if not bname then
      local okN, n = pcall(function() return L_PetStore:getPetBoxDisplayName(bi) end)
      if okN and type(n) == "string" and #n > 0 then bname = n end
    end
    if not bname then
      local okN2, n2 = pcall(function() return L_PetStore:getPetBoxName(bi) end)
      if okN2 and type(n2) == "string" and #n2 > 0 then bname = n2 end
    end
    box_names[bi] = bname or ("奇波小屋" .. bi .. "号")
    box_used[bi] = 0
  end

  local raw_pets = {}
  local okAll, petList = pcall(function() return L_PetStore:getPetList() end)
  if not okAll or type(petList) ~= "table" then
    return "读取奇波列表失败：" .. tostring(petList)
  end
  for _, p in pairs(petList) do
    if type(p) == "table" then raw_pets[#raw_pets + 1] = p end
  end

  package.loaded["__home_inv_ctx"] = {
    owner = owner,
    build_info = build_info,
    pet_to_build = pet_to_build,
    used_build_ids = used_build_ids,
    ranchs_list = ranchs_list,
    pet_to_ranch = pet_to_ranch,
    home_hub_guids = home_hub_guids,
    home_hub_set = home_hub_set,
    home_stationed_count = home_stationed_count,
    home_stationed_limit = home_stationed_limit,
    home_labor_base = home_labor_base,
    home_labor_limit = home_labor_limit,
    pasture_base = pasture_base,
    pasture_limit = pasture_limit,
    box_names = box_names,
    box_used = box_used,
    box_count = box_count,
    box_limit = box_limit,
    egg_count = egg_count,
    raw_pets = raw_pets,
    idx = 1,
    pets = {},
    species_map = {}
  }
  return "ready"
end
return "未找到奇波数据仓库"
