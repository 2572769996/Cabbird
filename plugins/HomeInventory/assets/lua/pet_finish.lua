local c = package.loaded["__home_inv_ctx"]
package.loaded["__home_inv_ctx"] = nil
if type(c) ~= "table" or c.idx <= #c.raw_pets then return "" end
local okOwner, owner = pcall(function() return tostring(L_PlayerStore:getPlayerId()) end)
if not okOwner or owner ~= c.owner then return "" end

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

local used_build_ids = c.used_build_ids
local ranchs_list = c.ranchs_list
local home_hub_guids = c.home_hub_guids
local home_stationed_count = c.home_stationed_count
local home_stationed_limit = c.home_stationed_limit
local home_labor_base = c.home_labor_base or 0
local home_labor_limit = c.home_labor_limit or 0
local pasture_base = c.pasture_base or 0
local pasture_limit = c.pasture_limit or 0
local box_names = c.box_names
local box_used = c.box_used
local box_count = c.box_count
local box_limit = c.box_limit
local egg_count = c.egg_count
local pets = c.pets
local species_map = c.species_map

-- 劳作效率配表（homeLaborEfficiencyTpl）：按奇波工种评分 laborGrade 索引。
-- 配表给的是"时间缩减"口径的原始数值（例：51 分采集 = 1650），这里不做换算，
-- 由调用方按工种取对应字段自行换算成"效率提升%"。
local labor_grades = {}
for _, p in ipairs(pets) do
  local li = p.labor_info
  if type(li) == "table" then
    for _, e in ipairs(li) do
      local g = tonumber(e.laborGrade) or 0
      if g > 0 then labor_grades[g] = true end
    end
  end
end
local labor_eff = {}
local okEff, eff_tpl = pcall(function() return L_GameTpl:getHomeLaborEfficiencyTpl() end)
if okEff and eff_tpl ~= nil then
  for g in pairs(labor_grades) do
    local okRow, row = pcall(function() return eff_tpl:getTplById(g) end)
    if okRow and row ~= nil then
      local item = {}
      for _, fld in ipairs({ "GatherTimeReduct", "WaterTimeReduct", "SeedHarvest", "SeedRecycle",
        "PastureTimeReduct", "AccessoryTimeReduct", "EggTimeReduct", "TimeReduct" }) do
        local okv, v = pcall(function() return row[fld] end)
        if okv and type(v) == "number" then item[fld] = math.floor(v) end
      end
      if next(item) ~= nil then labor_eff[tostring(g)] = item end
    end
  end
end

table.sort(pets, function(a, b)
  if a.box_index ~= b.box_index then return a.box_index < b.box_index end
  if a.box_slot ~= b.box_slot then return a.box_slot < b.box_slot end
  return a.pet_id < b.pet_id
end)

local species = {}
for _, sp in pairs(species_map) do species[#species + 1] = sp end
table.sort(species, function(a, b)
  if a.count ~= b.count then return a.count > b.count end
  return a.pet_id < b.pet_id
end)

local six_dim_names = {}
local labor_names = {}
local gene_names = {}
local gene_desc = {}
local home_talents = {}
local skill_info = {}
local feature_names = {}
local talent_grade_names = {}
local comprehension_rank_names = {}
local build_names = {}
local catch_item_names = {}
local hero_names = {}
local pet_catalog = {}

-- 读取已解锁的奇波图鉴 (L_CatalogStore:getAllCatalog)
if type(L_CatalogStore) == "table" then
  local okC, allC = pcall(function() return L_CatalogStore:getAllCatalog() end)
  if okC and type(allC) == "table" then
    local cmap = type(allC.petCatalogMap) == "table" and allC.petCatalogMap or {}
    local cdetail = type(allC.petCatalog) == "table" and allC.petCatalog or {}
    local seen_cid = {}
    local function add_cat(pid_raw)
      local pid = tonumber(pid_raw)
      if not pid or pid <= 0 or seen_cid[pid] then return end
      seen_cid[pid] = true
      local st = tonumber(cmap[pid] or cmap[tostring(pid)]) or 0
      local dt = cdetail[pid] or cdetail[tostring(pid)]
      local entry = {
        pet_id = pid,
        status = st,
        lv = 0,
        exp = 0,
        rewarded_lv = 0,
        obtain_count = 0,
        report_reward_times = 0,
        star_colors = {},
        tasks = {}
      }
      if type(dt) == "table" then
        entry.lv = tonumber(dt.lv) or 0
        entry.exp = tonumber(dt.exp) or 0
        entry.rewarded_lv = tonumber(dt.rewardedLv) or 0
        entry.obtain_count = tonumber(dt.obtainCount) or 0
        entry.report_reward_times = tonumber(dt.reportRewardTimes) or 0
        if type(dt.starColors) == "table" then
          local sc = {}
          for _, v in pairs(dt.starColors) do
            local nv = tonumber(v)
            if nv and nv > 0 then sc[#sc + 1] = nv end
          end
          table.sort(sc)
          entry.star_colors = sc
        end
        if type(dt.tasks) == "table" then
          local ts = {}
          for _, t in pairs(dt.tasks) do
            if type(t) == "table" then
              ts[#ts + 1] = {
                task_id = tonumber(t.task_id) or 0,
                count = tonumber(t.count) or 0,
                complete = t.complete == true
              }
            end
          end
          table.sort(ts, function(a, b) return a.task_id < b.task_id end)
          entry.tasks = ts
        end
      end
      -- 星结奇波：每种奇波前五次星结给星识经验，report_reward_times 就是已领次数（0～5）。
      -- 便捷字段：还差几只、是否已满。
      local star_soul_limit = 5
      local remaining = star_soul_limit - entry.report_reward_times
      if remaining < 0 then remaining = 0 end
      entry.star_soul_remaining = remaining
      entry.star_soul_done = entry.report_reward_times >= star_soul_limit
      pet_catalog[#pet_catalog + 1] = entry
    end
    for k in pairs(cmap) do add_cat(k) end
    for k in pairs(cdetail) do add_cat(k) end
    table.sort(pet_catalog, function(a, b) return a.pet_id < b.pet_id end)
  end
end

-- 收集用到的 laborId、gene_id、talent_id、skill_id、feature_id、pet_talent_id、catch_item、hero_id
local used_labors = {}
local used_genes = {}
local used_talents = {}
local used_skills = {}
local used_features = {}
local used_grades = {}
local used_catch_items = {}
local used_heroes = {}
for i = 1, #pets do
  local p = pets[i]
  if type(p.labor_info) == "table" then
    for _, lb in pairs(p.labor_info) do
      if type(lb) == "table" and tonumber(lb.laborId) then used_labors[tonumber(lb.laborId)] = true end
    end
  end
  if type(p.genes) == "table" then
    for _, gn in pairs(p.genes) do
      if type(gn) == "table" and tonumber(gn.gene_id) then used_genes[tonumber(gn.gene_id)] = true end
    end
  end
  if type(p.talent_ids) == "table" then
    for _, tid in pairs(p.talent_ids) do
      if tonumber(tid) and tonumber(tid) > 0 then used_talents[tonumber(tid)] = true end
    end
  end
  if type(p.skills) == "table" then
    for _, sk in pairs(p.skills) do
      if type(sk) == "number" and sk > 0 then
        used_skills[sk] = true
      elseif type(sk) == "table" then
        local sid = tonumber(sk.skill_id or sk.skillId or sk.id) or 0
        if sid > 0 then used_skills[sid] = true end
      end
    end
  end
  if p.feature_id and p.feature_id > 0 then used_features[p.feature_id] = true end
  if p.pet_talent_id and p.pet_talent_id > 0 then used_grades[p.pet_talent_id] = true end
  if p.catch_item and p.catch_item > 0 then used_catch_items[p.catch_item] = true end
  if p.hero_id and p.hero_id ~= "0" then used_heroes[p.hero_id] = true end
end

if type(L_GameTpl) == "table" then
  local okB, btpl = pcall(function() return L_GameTpl:getBattleInfoTpl() end)
  if okB and btpl then
    for _, aid in ipairs({ 1, 3, 5, 7, 229, 230 }) do
      local okR, row = pcall(function() return btpl:getTplById(aid) end)
      if okR and row then
        local okN, nm = pcall(function() return btpl:getName(row) end)
        if okN and type(nm) == "string" and #nm > 0 then six_dim_names[tostring(aid)] = nm end
      end
    end
  end
  -- 自动查找 HomeLaborType 配表获取家园劳作中文名
  local laborTpl = nil
  for _, mname in ipairs({ "getHomeLaborTypeTpl", "getHomeLaborTpl", "getLaborTypeTpl", "getPetLaborTpl" }) do
    if type(L_GameTpl[mname]) == "function" then
      local okL, t = pcall(function() return L_GameTpl[mname](L_GameTpl) end)
      if okL and t then laborTpl = t; break end
    end
  end
  if laborTpl then
    for lid in pairs(used_labors) do
      local okR, row = pcall(function() return laborTpl:getTplById(lid) end)
      if okR and row then
        for _, fn in ipairs({ "getLaborName", "getName", "getTitle" }) do
          if type(laborTpl[fn]) == "function" then
            local okN, nm = pcall(function() return laborTpl[fn](laborTpl, row) end)
            if okN and type(nm) == "string" and #nm > 0 then labor_names[tostring(lid)] = nm; break end
          end
        end
      end
    end
  end
end

-- 查询基因中文名
if type(L_PetStore) == "table" then
  for gid in pairs(used_genes) do
    local okG, nm = pcall(function() return L_PetStore:getGeneDisplayName(gid) end)
    if okG and type(nm) == "string" and #nm > 0 then
      gene_names[tostring(gid)] = nm
    end
  end
end
if next(gene_names) == nil and type(L_GameTpl) == "table" then
  for _, mname in ipairs({ "getPetDna", "getPetDnaTpl", "getPetGeneTpl", "getGeneTpl" }) do
    if type(L_GameTpl[mname]) == "function" then
      local okT, gtpl = pcall(function() return L_GameTpl[mname](L_GameTpl) end)
      if okT and gtpl then
        for gid in pairs(used_genes) do
          local okR, row = pcall(function() return gtpl:getTplById(gid) end)
          if okR and row then
            local okN, nm = pcall(function() return gtpl:getName(row) end)
            if okN and type(nm) == "string" and #nm > 0 then gene_names[tostring(gid)] = nm end
          end
        end
        break
      end
    end
  end
end

-- 自动从 L_GameTpl 中发现能查到样本 ID 的配表并读取中文名/描述（按表名排序+校验，避免 pairs 顺序不稳定撞错表）
local function find_tpl_for_id(sample_id, preferred_names, validator)
  if not sample_id or type(L_GameTpl) ~= "table" then return nil, nil end
  if type(preferred_names) == "table" then
    for _, pname in ipairs(preferred_names) do
      local okFn, fn = pcall(function() return L_GameTpl[pname] end)
      if okFn and type(fn) == "function" then
        local okT, tpl = pcall(fn, L_GameTpl)
        if okT and type(tpl) == "table" and type(tpl.getTplById) == "function" then
          local okR, row = pcall(tpl.getTplById, tpl, sample_id)
          if okR and row ~= nil and (not validator or validator(tpl, row)) then
            return tpl, pname
          end
        end
      end
    end
  end
  local mt = getmetatable(L_GameTpl)
  local sources = { L_GameTpl }
  if type(mt) == "table" and type(mt.__index) == "table" then sources[#sources + 1] = mt.__index end
  local candidates = {}
  local seen = {}
  for _, src in ipairs(sources) do
    for k, fn in pairs(src) do
      if type(k) == "string" and type(fn) == "function" and not seen[k] and k:sub(1, 3) == "get" and k:sub(-3) == "Tpl" then
        local kl = k:lower()
        if not kl:find("duel") and (kl:find("talent") or kl:find("buff") or kl:find("skill") or kl:find("home") or kl:find("pet") or kl:find("gene") or kl:find("dna") or kl:find("labor")) then
          seen[k] = true
          candidates[#candidates + 1] = { name = k, fn = fn }
        end
      end
    end
  end
  table.sort(candidates, function(a, b) return a.name < b.name end)
  for _, c in ipairs(candidates) do
    local okT, tpl = pcall(c.fn, L_GameTpl)
    if okT and type(tpl) == "table" and type(tpl.getTplById) == "function" then
      local okR, row = pcall(tpl.getTplById, tpl, sample_id)
      if okR and row ~= nil and (not validator or validator(tpl, row)) then
        return tpl, c.name
      end
    end
  end
  return nil, nil
end

local function read_tpl_text(tpl, row, fn_list)
  for _, fn in ipairs(fn_list) do
    if type(tpl[fn]) == "function" then
      local ok, v = pcall(tpl[fn], tpl, row)
      if ok and type(v) == "string" and #v > 0 then return v end
    end
  end
  return ""
end

local sample_talent_id = next(used_talents)
local talentTpl = find_tpl_for_id(
  sample_talent_id,
  { "getHomeTalentTpl", "getPetHomeTalentTpl", "getHomePetTalentTpl", "getTalentTpl" },
  function(tpl, row)
    local nm = read_tpl_text(tpl, row, { "getTalentName", "getName", "getBuffName", "getSkillName", "getTitle" })
    return #nm > 0 and not nm:match("^%d+$")
  end
)
if talentTpl then
  for tid in pairs(used_talents) do
    local okR, row = pcall(talentTpl.getTplById, talentTpl, tid)
    if okR and row ~= nil then
      local tname = read_tpl_text(talentTpl, row, { "getTalentName", "getName", "getBuffName", "getSkillName", "getTitle" })
      local tdesc = read_tpl_text(talentTpl, row, { "getTalentDescription", "getBuffDescription", "getSkillDescription", "getDesc", "getDescription", "getBuffDes", "getDes" })
      local tlv = 0
      for _, fn in ipairs({ "getTalentLevel", "getLevel", "getBuffLevel", "getSkillLevel" }) do
        if type(talentTpl[fn]) == "function" then
          local okL, lv = pcall(talentTpl[fn], talentTpl, row)
          if okL and type(lv) == "number" then tlv = lv; break end
        end
      end
      home_talents[tostring(tid)] = { name = tname, desc = tdesc, level = tlv }
    end
  end
end

-- 技能名称、描述与冷却 (skillTpl + skillLevelTpl)
local sample_skill_id = next(used_skills)
local skillTpl = find_tpl_for_id(sample_skill_id, { "getSkillTpl", "getPetSkillTpl" })
local skillLvTpl = nil
if type(L_GameTpl) == "table" and type(L_GameTpl.getSkillLevelTpl) == "function" then
  local okSL, t = pcall(function() return L_GameTpl:getSkillLevelTpl() end)
  if okSL and type(t) == "table" then skillLvTpl = t end
end

local function lookup_skill_desc_cd(sid, slv)
  if not skillLvTpl then return "", 0 end
  local okR, lrow = pcall(function() return skillLvTpl:getTplById(sid, slv or 1) end)
  if (not okR or not lrow) then
    okR, lrow = pcall(function() return skillLvTpl:getTplById(sid) end)
  end
  if not okR or not lrow then return "", 0 end
  local desc = read_tpl_text(skillLvTpl, lrow, { "getSkillDescribe", "getSkillDesc", "getDescribe", "getDesc", "getDescription", "getDes" })
  local cd = 0
  for _, fn in ipairs({ "getCd", "getCoolDown", "getSkillCd", "getCooldown" }) do
    if type(skillLvTpl[fn]) == "function" then
      local okC, cv = pcall(skillLvTpl[fn], skillLvTpl, lrow)
      if okC and type(cv) == "number" then cd = cv; break end
    end
  end
  if cd == 0 and type(lrow) == "table" then
    cd = tonumber(lrow.cd or lrow.coolDown or lrow.skillCd) or 0
  end
  return desc, cd
end

if skillTpl then
  for sid in pairs(used_skills) do
    local okR, row = pcall(skillTpl.getTplById, skillTpl, sid)
    if okR and row ~= nil then
      local sname = read_tpl_text(skillTpl, row, { "getName", "getSkillName", "getTitle" })
      local sdesc, scd = lookup_skill_desc_cd(sid, 1)
      local elem = type(row) == "table" and row.skillElement or nil
      skill_info[tostring(sid)] = { name = sname, desc = sdesc, cd = scd, element = elem }
    end
  end
end

-- 基因中文名、品质、评分与效果描述（通过 geneTpl:getSkill -> skillLevelTpl 查效果文案）
local sample_gene_id = next(used_genes)
local geneTpl = find_tpl_for_id(sample_gene_id, { "getPetDna", "getPetDnaTpl", "getPetGeneTpl", "getGeneTpl" })
if geneTpl then
  for gid in pairs(used_genes) do
    local okR, row = pcall(geneTpl.getTplById, geneTpl, gid)
    if okR and row ~= nil then
      if not gene_names[tostring(gid)] then
        local nm = read_tpl_text(geneTpl, row, { "getName", "getGeneName", "getTitle" })
        if #nm > 0 then gene_names[tostring(gid)] = nm end
      end
      local gdesc = ""
      if type(geneTpl.getSkill) == "function" then
        local okSk, gsid = pcall(geneTpl.getSkill, geneTpl, row)
        if okSk and type(gsid) == "number" and gsid > 0 then
          gdesc = lookup_skill_desc_cd(gsid, 1)
        end
      end
      local rarity = type(row) == "table" and tonumber(row.rarity) or 0
      local score = type(row) == "table" and tonumber(row.gradeScore) or 0
      local gtype = type(row) == "table" and tonumber(row.type) or 0
      gene_desc[tostring(gid)] = { desc = gdesc, rarity = rarity or 0, score = score or 0, type = gtype or 0 }
    end
  end
end

-- 奇波特性字典 (feature_id -> featTpl:getFeature)
local featTpl, gradeTpl = nil, nil
if type(L_GameTpl) == "table" then
  for _, mname in ipairs({ "getPetFeatureTpl", "getFeatureTpl", "getPetPersonalityTpl" }) do
    if type(L_GameTpl[mname]) == "function" then
      local okT, t = pcall(function() return L_GameTpl[mname](L_GameTpl) end)
      if okT and t then featTpl = t; break end
    end
  end
  if featTpl then
    for fid in pairs(used_features) do
      local okR, row = pcall(featTpl.getTplById, featTpl, fid)
      if okR and row ~= nil then
        local fnm = read_tpl_text(featTpl, row, { "getFeature", "getFeatureName", "getTitle" })
        feature_names[tostring(fid)] = { name = fnm }
      end
    end
  end

  -- 综合资质与六维评级档位字典 (1~12 全量扫描 -> row.name + row.grade)
  for _, mname in ipairs({ "getPetTalentGradeTpl", "getPetGradeTpl", "getPetTalentTpl" }) do
    if type(L_GameTpl[mname]) == "function" then
      local okT, t = pcall(function() return L_GameTpl[mname](L_GameTpl) end)
      if okT and t then gradeTpl = t; break end
    end
  end
  if gradeTpl then
    for gid = 1, 12 do
      local okR, row = pcall(gradeTpl.getTplById, gradeTpl, gid)
      if okR and type(row) == "table" then
        local gnm = tostring(row.name or "")
        if #gnm > 0 then
          talent_grade_names[tostring(gid)] = { name = gnm, range = row.grade }
        end
      end
    end
  end

  -- 六维单维评级字典 (comprehension[].level / six_dim_level[].currentLevel: 1~9 -> F~SSS)
  local fallback_ranks = { "F", "E", "D", "C", "B", "A", "S", "SS", "SSS" }
  for lv = 1, 9 do
    local k = tostring(lv)
    local from_tpl = talent_grade_names[k] and talent_grade_names[k].name or ""
    comprehension_rank_names[k] = (#from_tpl > 0) and from_tpl or fallback_ranks[lv]
  end

  -- 家园建筑名称字典 (build_id)
  local bldTpl = nil
  for _, mname in ipairs({ "getHomeBuildingTpl", "getHomeBuildTpl" }) do
    if type(L_GameTpl[mname]) == "function" then
      local okT, t = pcall(function() return L_GameTpl[mname](L_GameTpl) end)
      if okT and t then bldTpl = t; break end
    end
  end
  if bldTpl then
    for bid in pairs(used_build_ids) do
      local okR, row = pcall(bldTpl.getTplById, bldTpl, bid)
      if okR and row ~= nil then
        local bnm = read_tpl_text(bldTpl, row, { "getName", "getBuildName", "getBuildingName", "getTitle" })
        if #bnm > 0 then build_names[tostring(bid)] = bnm end
      end
    end
  end

  -- 星结卡名称字典 (catch_item -> CommonItemTpl)
  local okCI, ciTpl = pcall(function() return L_GameTpl:getCommonItemTpl() end)
  if okCI and ciTpl then
    for cid in pairs(used_catch_items) do
      local okR, row = pcall(ciTpl.getTplById, ciTpl, cid)
      if okR and row ~= nil then
        local cnm = read_tpl_text(ciTpl, row, { "getName", "getItemName", "getTitle" })
        if #cnm > 0 then catch_item_names[tostring(cid)] = cnm end
      end
    end
  end

  -- 角色名称字典 (hero_id/GUID -> {config_id, name})
  local heroTpl = nil
  for _, mname in ipairs({ "getHeroTpl", "getHeroInfoTpl", "getRoleTpl" }) do
    if type(L_GameTpl[mname]) == "function" then
      local okT, t = pcall(function() return L_GameTpl[mname](L_GameTpl) end)
      if okT and t then heroTpl = t; break end
    end
  end
  local hero_by_guid = {}
  local function record_hero(h, fallback_key)
    if h == nil then return end
    local hg = nil
    if type(L_HeroStore) == "table" and type(L_HeroStore.getHeroGuid) == "function" then
      local okG, gv = pcall(L_HeroStore.getHeroGuid, L_HeroStore, h)
      if okG and gv ~= nil and tostring(gv) ~= "0" then hg = tostring(gv) end
    end
    if not hg then
      local okF, fv = pcall(function() return h.guid or h.hero_id or h.id end)
      if okF and fv ~= nil and tostring(fv) ~= "0" then hg = tostring(fv) end
    end
    if not hg and fallback_key ~= nil and tostring(fallback_key) ~= "0" then
      hg = tostring(fallback_key)
    end
    if hg then hero_by_guid[hg] = h end
  end
  if type(L_HeroStore) == "table" and type(L_HeroStore.getAllHero) == "function" then
    local okH, hlist = pcall(L_HeroStore.getAllHero, L_HeroStore)
    if okH and hlist ~= nil then
      if type(hlist) == "table" then
        for k, h in pairs(hlist) do record_hero(h, k) end
      else
        local okE, e = pcall(function() return hlist:GetEnumerator() end)
        if okE and e ~= nil then
          while e:MoveNext() do
            local cur = e.Current
            local okKV, k, v = pcall(function() return cur.Key, cur.Value end)
            if okKV and v ~= nil then record_hero(v, k) else record_hero(cur, nil) end
          end
          pcall(function() e:Dispose() end)
        end
      end
    end
  end
  for hguid in pairs(used_heroes) do
    local h = hero_by_guid[hguid]
    if h == nil and type(L_HeroStore) == "table" and type(L_HeroStore.getHero) == "function" then
      local okH, hv = pcall(L_HeroStore.getHero, L_HeroStore, hguid)
      if okH and hv ~= nil then h = hv end
    end
    local cfg_id = 0
    if h ~= nil then
      if type(L_HeroStore) == "table" and type(L_HeroStore.getHeroConfigId) == "function" then
        local okC, cv = pcall(L_HeroStore.getHeroConfigId, L_HeroStore, h)
        if okC and type(cv) == "number" and cv > 0 then cfg_id = cv end
      end
      if cfg_id == 0 then
        local okF, fv = pcall(function() return h.configId or h.config_id or h.heroConfigId or h.hero_config_id or h.heroId or h.id end)
        if okF and type(fv) == "number" and fv > 0 then cfg_id = fv end
      end
    end
    local hname = ""
    if cfg_id > 0 and heroTpl then
      local okR, row = pcall(heroTpl.getTplById, heroTpl, cfg_id)
      if okR and row ~= nil then
        hname = read_tpl_text(heroTpl, row, { "getName", "getHeroName", "getTitle" })
      end
    end
    hero_names[hguid] = { config_id = cfg_id, name = hname }
  end
end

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
out[#out + 1] = '  "six_dim_names": ' .. json_val(six_dim_names) .. ','
out[#out + 1] = '  "labor_names": ' .. json_val(labor_names) .. ','
out[#out + 1] = '  "labor_efficiency": ' .. json_val(labor_eff) .. ','
out[#out + 1] = '  "home_talents": ' .. json_val(home_talents) .. ','
out[#out + 1] = '  "skill_info": ' .. json_val(skill_info) .. ','
out[#out + 1] = '  "gene_names": ' .. json_val(gene_names) .. ','
out[#out + 1] = '  "gene_desc": ' .. json_val(gene_desc) .. ','
out[#out + 1] = '  "feature_names": ' .. json_val(feature_names) .. ','
out[#out + 1] = '  "talent_grade_names": ' .. json_val(talent_grade_names) .. ','
out[#out + 1] = '  "comprehension_rank_names": ' .. json_val(comprehension_rank_names or {}) .. ','
out[#out + 1] = '  "build_names": ' .. json_val(build_names) .. ','
out[#out + 1] = '  "catch_item_names": ' .. json_val(catch_item_names) .. ','
out[#out + 1] = '  "hero_names": ' .. json_val(hero_names) .. ','
out[#out + 1] = '  "home_stationed_count": ' .. home_stationed_count .. ','
out[#out + 1] = '  "home_stationed_limit": ' .. home_stationed_limit .. ','
out[#out + 1] = '  "home_labor_base": ' .. home_labor_base .. ','
out[#out + 1] = '  "home_labor_limit": ' .. home_labor_limit .. ','
out[#out + 1] = '  "pasture_base": ' .. pasture_base .. ','
out[#out + 1] = '  "pasture_limit": ' .. pasture_limit .. ','
out[#out + 1] = '  "home_hub_pet_guids": ' .. json_val(home_hub_guids) .. ','
out[#out + 1] = '  "pet_catalog_count": ' .. #pet_catalog .. ','
out[#out + 1] = '  "pet_catalog": ' .. json_val(pet_catalog) .. ','
out[#out + 1] = '  "ranchs": ' .. json_val(ranchs_list) .. ','
out[#out + 1] = '  "total_pets": ' .. #pets .. ','
out[#out + 1] = '  "unique_species": ' .. #species .. ','
out[#out + 1] = '  "box_count": ' .. box_count .. ','
out[#out + 1] = '  "box_limit": ' .. box_limit .. ','
out[#out + 1] = '  "egg_count": ' .. egg_count .. ','

out[#out + 1] = '  "boxes": ['
for bi = 1, box_count do
  local comma = (bi < box_count) and "," or ""
  out[#out + 1] = string.format(
    '    {"index": %d, "name": %s, "count": %d, "limit": %d}%s',
    bi, json_str(box_names[bi] or ("奇波小屋 " .. bi)), box_used[bi] or 0, box_limit, comma
  )
end
out[#out + 1] = "  ],"

out[#out + 1] = '  "species_counts": ['
for i = 1, #species do
  local sp = species[i]
  local bl = {}
  for bi in pairs(sp.box_set) do bl[#bl + 1] = bi end
  table.sort(bl)
  local bstr = {}
  for j = 1, #bl do bstr[#bstr + 1] = tostring(bl[j]) end
  local comma = (i < #species) and "," or ""
  out[#out + 1] = string.format(
    '    {"pet_id": %d, "name": %s, "count": %d, "flash_count": %d, "color_count": %d, "special_count": %d, "boxes": [%s]}%s',
    sp.pet_id, json_str(sp.name), sp.count, sp.flash_count, sp.color_count, sp.special_count, table.concat(bstr, ", "), comma
  )
end
out[#out + 1] = "  ],"

out[#out + 1] = '  "pets": ['
for i = 1, #pets do
  local p = pets[i]
  local comma = (i < #pets) and "," or ""
  out[#out + 1] = string.format(
    '    {"guid": %s, "pet_id": %d, "name": %s, "lv": %d, "rank": %d, "grade": %d, "grade_rank": %d, "speed": %s, "mount_speed": %s, "mount_roulette_pos": %d, "satiety": %s, "favor_lv": %d, "favor_val": %s, "hero_id": %s, "catch_lv": %d, "catch_item": %d, "mutation_times": %d, "mutation_info": %s, "special": %d, "color": %d, "is_flash": %s, "is_color": %s, "is_special": %s, "is_lock": %s, "box_index": %d, "box_name": %s, "box_slot": %d, "work_build_guid": %s, "work_build_id": %d, "work_block_id": %d, "work_status": %d, "work_pause": %s, "capacity_id": %d, "show_build_guid": %s, "in_home_hub": %s, "ranch_block_id": %d, "ranch_role": %s, "ranch_slot": %d, "comprehension": %s, "six_dim_level": %s, "panel_attrs": %s, "labor_info": %s, "talent_ids": %s, "pet_talent_id": %d, "feature_id": %d, "skills": %s, "genes": %s}%s',
    json_str(p.guid), math.floor(p.pet_id), json_str(p.name), math.floor(p.lv), math.floor(p.rank), math.floor(p.grade), math.floor(p.grade_rank),
    json_val(p.speed), json_val(p.mount_speed), math.floor(p.mount_roulette_pos), json_val(p.satiety),
    math.floor(p.favor_lv), json_val(p.favor_val), json_str(p.hero_id), math.floor(p.catch_lv), math.floor(p.catch_item), math.floor(p.mutation_times), json_val(p.mutation_info),
    math.floor(p.special), math.floor(p.color),
    p.is_flash and "true" or "false", p.is_color and "true" or "false", p.is_special and "true" or "false", p.is_lock and "true" or "false",
    math.floor(p.box_index), json_str(p.box_name), math.floor(p.box_slot), json_val(p.work_build_guid), math.floor(p.work_build_id), math.floor(p.work_block_id),
    math.floor(p.work_status), p.work_pause and "true" or "false", math.floor(p.capacity_id), json_val(p.show_build_guid), p.in_home_hub and "true" or "false",
    math.floor(p.ranch_block_id), json_str(p.ranch_role), math.floor(p.ranch_slot),
    json_val(p.comprehension), json_val(p.six_dim_level), json_val(p.panel_attrs), json_val(p.labor_info),
    json_val(p.talent_ids), math.floor(p.pet_talent_id), math.floor(p.feature_id), json_val(p.skills), json_val(p.genes), comma
  )
end
out[#out + 1] = "  ]"
out[#out + 1] = "}"

return table.concat(out, "\n") .. "\n"
