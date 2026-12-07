local c = package.loaded["__home_inv_ctx"]
if type(c) ~= "table" then return "no-context" end
local okOwner, owner = pcall(function() return tostring(L_PlayerStore:getPlayerId()) end)
if not okOwner or owner ~= c.owner then
  package.loaded["__home_inv_ctx"] = nil
  return "account-changed"
end
local raw_pets = c.raw_pets
local total = #raw_pets
if c.idx > total then return "done" end

local build_info = c.build_info
local pet_to_build = c.pet_to_build
local pet_to_ranch = c.pet_to_ranch
local home_hub_guids = c.home_hub_guids
local home_hub_set = c.home_hub_set
local box_names = c.box_names
local box_used = c.box_used
local pets = c.pets
local species_map = c.species_map

local limit = math.min(total, c.idx + 59)
for ri_idx = c.idx, limit do
  local p = raw_pets[ri_idx]
      if type(p) == "table" then
        local guid = tostring(p.guid or "")
        local pid = tonumber(p.petId or p.id) or 0
        local pname = tostring(p.pet_name or "")
        local lv = tonumber(p.lv or p.base_lv) or 0
        local rank = tonumber(p.rank) or 0
        local grade = tonumber(p.grade) or 0
        local box_raw = tonumber(p.box_id) or 0
        local box_idx = box_raw > 0 and math.floor(box_raw / 100) or 0
        local box_slot = box_raw > 0 and (box_raw % 100) or 0
        local box_name = (box_idx > 0 and box_names[box_idx]) or (box_idx > 0 and ("奇波小屋 " .. box_idx) or "")
        if box_idx > 0 then box_used[box_idx] = (box_used[box_idx] or 0) + 1 end

        local is_lock = p.is_lock == true
        local special_val = tonumber(p.special) or 0
        local color_val = tonumber(p.color) or 0
        local is_flash, is_color, is_special = false, false, false
        for _, arg in ipairs({ p.guid, p }) do
          if not is_flash then
            local okF, vf = pcall(function() return L_PetStore:getIsFlash(arg) end)
            if okF and vf == true then is_flash = true end
          end
          if not is_color then
            local okC, vc = pcall(function() return L_PetStore:getIsColor(arg) end)
            if okC and vc == true then is_color = true end
          end
          if not is_special then
            local okS, vs = pcall(function() return L_PetStore:getIsSpecial(arg) end)
            if okS and vs == true then is_special = true end
          end
        end
        if not is_flash and (special_val == 2 or special_val == 3) then is_flash = true end
        if not is_color and (color_val > 0 or special_val == 1 or special_val == 3) then is_color = true end
        if not is_special and (special_val > 0 or color_val > 0 or is_flash or is_color) then is_special = true end

        local work_guid, work_build_id, work_block_id = "0", 0, 0
        local bi = pet_to_build[guid]
        if bi then
          work_guid = bi.build_guid or "0"
          work_build_id = bi.build_id or 0
          work_block_id = bi.block_id or 0
        else
          local okW, wg = pcall(function() return L_PetStore:getWorkBuildingGuid(p.guid) end)
          if not okW or wg == nil or tostring(wg) == "0" then
            okW, wg = pcall(function() return L_PetStore:getWorkBuildingGuid(p) end)
          end
          if okW and wg ~= nil and tostring(wg) ~= "0" then
            work_guid = tostring(wg)
            local bi2 = build_info[work_guid]
            if bi2 then work_build_id = bi2.build_id or 0; work_block_id = bi2.block_id or 0 end
          end
        end

        local comp_raw = type(p.comprehension) == "table" and p.comprehension or nil
        if not comp_raw then
          local okCmp, cv = pcall(function() return L_PetStore:getPetComprehension(p) end)
          if okCmp and type(cv) == "table" then comp_raw = cv end
        end
        local six_lv = nil
        local okSL, slv = pcall(function() return L_PetStore:getPetComprehensionSixDimLevel(p) end)
        if okSL and slv ~= nil then six_lv = slv end

        local labor_info = type(p.laborInfoList) == "table" and p.laborInfoList or nil
        if not labor_info then
          local okLb, lbv = pcall(function() return L_PetStore:getPetLaborInfoList(p) end)
          if okLb and type(lbv) == "table" then labor_info = lbv end
        end
        local genes = type(p.gene_infos) == "table" and p.gene_infos or nil
        local talent_ids = type(p.talent_id) == "table" and p.talent_id or nil
        if not talent_ids then
          local okTl, tlv = pcall(function() return L_PetStore:getPetTalentIdList(p) end)
          if okTl and type(tlv) == "table" then talent_ids = tlv end
        end
        local feature_id = tonumber(p.feature) or 0
        local pet_talent_id = tonumber(p.petTalentId) or 0
        local panel_attrs = nil
        local grade_rank = 0
        local function extract_nonzero_map(tbl)
          if type(tbl) ~= "table" then return nil end
          local m, ok_any = {}, false
          for _, aid in ipairs({ 1, 3, 5, 7, 229, 230 }) do
            local v = tbl[aid] or tbl[tostring(aid)]
            if type(v) == "number" and v > 0 then m[tostring(aid)] = v; ok_any = true end
          end
          return ok_any and m or nil
        end
        for _, fn_name in ipairs({ "getPetProperty", "getPetProperty_New", "getPetPropertyMap", "getPetOriginalProperty_New" }) do
          if (not panel_attrs or grade_rank == 0) and type(L_PetStore[fn_name]) == "function" then
            local ok1, r1 = pcall(L_PetStore[fn_name], L_PetStore, p)
            local got = ok1 and extract_nonzero_map(r1) or nil
            if not got and p.guid then
              ok1, r1 = pcall(L_PetStore[fn_name], L_PetStore, p.guid)
              got = ok1 and extract_nonzero_map(r1) or nil
            end
            if got and not panel_attrs then panel_attrs = got end
            if ok1 and type(r1) == "table" and grade_rank == 0 then
              local gr = tonumber(r1.gradeRank)
              if gr and gr > 0 then grade_rank = gr end
            end
          end
        end
        if not panel_attrs then
          local tmp, ok_any = {}, false
          for _, aid in ipairs({ 1, 3, 5, 7, 229, 230 }) do
            local okV, val = pcall(function() return L_PetStore:getPetAttFinalValue(p.guid, aid) end)
            if not okV or type(val) ~= "number" or val <= 0 then
              okV, val = pcall(function() return L_PetStore:getPetAttFinalValue(p, aid) end)
            end
            if okV and type(val) == "number" and val > 0 then tmp[tostring(aid)] = val; ok_any = true end
          end
          if ok_any then panel_attrs = tmp end
        end

        local skills = nil
        if type(p.skills) == "table" and next(p.skills) ~= nil then
          skills = p.skills
        elseif type(p.skillSlotInfo) == "table" and next(p.skillSlotInfo) ~= nil then
          skills = p.skillSlotInfo
        else
          local okSk, sk = pcall(function() return L_PetStore:getPetSkills(p.guid) end)
          if not okSk or type(sk) ~= "table" then okSk, sk = pcall(function() return L_PetStore:getPetSkills(p) end) end
          if okSk and type(sk) == "table" then skills = sk end
        end

        local ri = pet_to_ranch[guid]
        local ranch_block_id = ri and ri.block_id or 0
        local ranch_role = ri and ri.role or ""
        local ranch_slot = ri and ri.slot or 0

        local work_status = tonumber(p.work_status) or 0
        local work_pause = p.work_pause == true
        local capacity_id = tonumber(p.capacity_id) or 0
        local show_build_guid = tostring(p.show_build_guid or "0")
        local in_home_hub = home_hub_set[guid] == true or work_status == 7
        if in_home_hub and not home_hub_set[guid] then
          home_hub_set[guid] = true
          home_hub_guids[#home_hub_guids + 1] = guid
        end

        local raw_speed = tonumber(p.speed) or 0
        local mount_speed = 0
        if type(L_MountManager) == "table" and type(L_MountManager.getMountSpeed) == "function" then
          local okMs, ms = pcall(function() return L_MountManager:getMountSpeed(p.guid) end)
          if (not okMs or type(ms) ~= "number" or ms <= 0) then
            okMs, ms = pcall(function() return L_MountManager:getMountSpeed(p) end)
          end
          if okMs and type(ms) == "number" and ms > 0 then
            mount_speed = ms
          end
        end
        local mount_roulette_pos = tonumber(p.roulette_pos) or 0
        local satiety = tonumber(p.satiety or p.satiety_val) or 0
        local favor_lv = tonumber(p.favor_lv) or 0
        local favor_val = tonumber(p.favor_val) or 0
        local hero_id = (p.hero_id ~= nil and tostring(p.hero_id) ~= "0") and tostring(p.hero_id) or "0"
        local catch_lv = tonumber(p.catchLevel) or 0
        local catch_item = tonumber(p.catch_item) or 0
        local mutation_times = tonumber(p.mutation_times) or 0
        local mutation_info = type(p.mutation_info) == "table" and p.mutation_info or nil

        pets[#pets + 1] = {
          guid = guid,
          pet_id = pid,
          name = pname,
          lv = lv,
          rank = rank,
          grade = grade,
          grade_rank = grade_rank,
          speed = raw_speed,
          mount_speed = mount_speed,
          mount_roulette_pos = mount_roulette_pos,
          satiety = satiety,
          favor_lv = favor_lv,
          favor_val = favor_val,
          hero_id = hero_id,
          catch_lv = catch_lv,
          catch_item = catch_item,
          mutation_times = mutation_times,
          mutation_info = mutation_info,
          special = special_val,
          color = color_val,
          is_flash = is_flash,
          is_color = is_color,
          is_special = is_special,
          is_lock = is_lock,
          box_index = box_idx,
          box_name = box_name,
          box_slot = box_slot,
          work_build_guid = work_guid,
          work_build_id = work_build_id,
          work_block_id = work_block_id,
          work_status = work_status,
          work_pause = work_pause,
          capacity_id = capacity_id,
          show_build_guid = show_build_guid,
          in_home_hub = in_home_hub,
          ranch_block_id = ranch_block_id,
          ranch_role = ranch_role,
          ranch_slot = ranch_slot,
          comprehension = comp_raw,
          six_dim_level = six_lv,
          panel_attrs = panel_attrs,
          labor_info = labor_info,
          talent_ids = talent_ids,
          pet_talent_id = pet_talent_id,
          feature_id = feature_id,
          skills = skills,
          genes = genes
        }

        if pid > 0 then
          local sp = species_map[pid]
          if not sp then
            sp = { pet_id = pid, name = pname, count = 0, flash_count = 0, color_count = 0, special_count = 0, box_set = {} }
            species_map[pid] = sp
          end
          sp.count = sp.count + 1
          if is_flash then sp.flash_count = sp.flash_count + 1 end
          if is_color then sp.color_count = sp.color_count + 1 end
          if is_special then sp.special_count = sp.special_count + 1 end
          if box_idx > 0 then sp.box_set[box_idx] = true end
        end
      end
end
c.idx = limit + 1
return (c.idx > total) and "done" or "more"
