local KEY = "__cabbird_home_inventory_scan"
local scan = package.loaded[KEY]
if type(scan) ~= "thread" then
  scan = coroutine.create(function()
local okOwner, owner = pcall(function() return tostring(L_PlayerStore:getPlayerId()) end)
if not okOwner or owner == "" or owner == "0" then return "no-player" end
-- release_scan.lua -- the pets of the warehouse, as the rules need to see them.
--
-- The comments of this script are written in Chinese, for they speak of the
-- things of the game, and the names of those things are the names of the
-- game.
--
-- The script reads the pets of the player from the store of the game and the
-- tables the rules need, and it gives them back as JSON.  It does not change
-- anything in the game.
--
-- The fields are the ones the rules of the release assistant work on, and
-- the tables are the ones that tell a word from gold, a talent from the work
-- it does, and the species of a pet.

local function json_str(s)
  s = tostring(s or "")
  s = s:gsub("\\", "\\\\"):gsub('"', '\\"'):gsub("\r", "\\r"):gsub("\n", "\\n"):gsub("\t", "\\t")
  s = s:gsub("[%z\1-\31]", function(c) return string.format("\\u%04X", string.byte(c)) end)
  return '"' .. s .. '"'
end

local function json_val(v, depth)
  depth = depth or 0
  if depth > 5 then return "null" end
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

-- 从 L_GameTpl 中找出能查到样本 ID 的配表（按表名排序 + 校验，避免 pairs 顺序不稳定撞错表）
local function find_tpl_for_id(sample_id, preferred_names)
  if not sample_id or type(L_GameTpl) ~= "table" then return nil, nil end
  if type(preferred_names) == "table" then
    for _, pname in ipairs(preferred_names) do
      local okFn, fn = pcall(function() return L_GameTpl[pname] end)
      if okFn and type(fn) == "function" then
        local okT, tpl = pcall(fn, L_GameTpl)
        if okT and type(tpl) == "table" and type(tpl.getTplById) == "function" then
          local okR, row = pcall(tpl.getTplById, tpl, sample_id)
          if okR and row ~= nil then return tpl, pname end
        end
      end
    end
  end
  local mt = getmetatable(L_GameTpl)
  local sources = { L_GameTpl }
  if type(mt) == "table" and type(mt.__index) == "table" then sources[#sources + 1] = mt.__index end
  local candidates, seen = {}, {}
  for _, src in ipairs(sources) do
    for k, fn in pairs(src) do
      if type(k) == "string" and type(fn) == "function" and not seen[k] and k:sub(1, 3) == "get" and k:sub(-3) == "Tpl" then
        local kl = k:lower()
        if not kl:find("duel") and (kl:find("talent") or kl:find("buff") or kl:find("skill") or
            kl:find("home") or kl:find("pet") or kl:find("gene") or kl:find("dna") or kl:find("labor")) then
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
      if okR and row ~= nil then return tpl, c.name end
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

local function read_tpl_number(tpl, row, fn_list)
  for _, fn in ipairs(fn_list) do
    if type(tpl[fn]) == "function" then
      local ok, v = pcall(tpl[fn], tpl, row)
      if ok and type(v) == "number" then return v end
    end
  end
  return 0
end

if type(L_PetStore) ~= "table" then return "no-store" end

local okAll, petList = pcall(function() return L_PetStore:getPetList() end)
if not okAll or type(petList) ~= "table" then return "no-list" end

-- 名字收集：先记下用到的 id，之后只查这些
local used_genes, used_talents, used_labors = {}, {}, {}
local raw_pets = {}
  for _, p in pairs(petList) do
    if type(p) == "table" then
      raw_pets[#raw_pets + 1] = p
      for _, g in pairs(p.gene_infos or {}) do
        if type(g) == "table" and tonumber(g.gene_id) then used_genes[tonumber(g.gene_id)] = true end
      end
      for _, t in pairs(p.talent_id or {}) do
        if tonumber(t) then used_talents[tonumber(t)] = true end
      end
      for _, l in pairs(p.laborInfoList or {}) do
        if type(l) == "table" and tonumber(l.laborId) then used_labors[tonumber(l.laborId)] = true end
      end
    end
  end

-- 基因品质（金词条：rarity >= 5）
local gene_rarity = {}
local sample_gene = next(used_genes)
local geneTpl = find_tpl_for_id(sample_gene, { "getPetDna", "getPetDnaTpl", "getPetGeneTpl", "getGeneTpl" })
if geneTpl then
  for gid in pairs(used_genes) do
    local okR, row = pcall(geneTpl.getTplById, geneTpl, gid)
    if okR and row ~= nil then
      local rarity = 0
      if type(row) == "table" then rarity = tonumber(row.rarity) or 0 end
      if rarity == 0 then
        rarity = read_tpl_number(geneTpl, row, { "getRarity", "getQuality", "getGrade" })
      end
      gene_rarity[tostring(gid)] = rarity
    end
  end
end

-- 家园天赋：名字与等级
local talent_names, talent_level = {}, {}
local sample_talent = next(used_talents)
local talentTpl = find_tpl_for_id(sample_talent,
  { "getHomeTalentTpl", "getPetHomeTalentTpl", "getHomePetTalentTpl", "getTalentTpl" })
if talentTpl then
  for tid in pairs(used_talents) do
    local okR, row = pcall(talentTpl.getTplById, talentTpl, tid)
    if okR and row ~= nil then
      local nm = read_tpl_text(talentTpl, row, { "getTalentName", "getName", "getBuffName", "getTitle" })
      local lv = read_tpl_number(talentTpl, row, { "getTalentLevel", "getLevel", "getBuffLevel", "getSkillLevel" })
      talent_names[tostring(tid)] = nm
      talent_level[tostring(tid)] = lv
    end
  end
end

-- 家园工种名
local labor_names = {}
local laborTpl = nil
if type(L_GameTpl) == "table" then
  for _, mname in ipairs({ "getHomeLaborTypeTpl", "getHomeLaborTpl", "getLaborTypeTpl", "getPetLaborTpl" }) do
    if type(L_GameTpl[mname]) == "function" then
      local okL, t = pcall(function() return L_GameTpl[mname](L_GameTpl) end)
      if okL and t then laborTpl = t; break end
    end
  end
end
if laborTpl then
  for lid in pairs(used_labors) do
    local okR, row = pcall(laborTpl.getTplById, laborTpl, lid)
    if okR and row then
      local nm = ""
      for _, fn in ipairs({ "getLaborName", "getName", "getTitle" }) do
        if type(laborTpl[fn]) == "function" then
          local okN, v = pcall(function() return laborTpl[fn](laborTpl, row) end)
          if okN and type(v) == "string" and #v > 0 then nm = v; break end
        end
      end
      labor_names[tostring(lid)] = nm
    end
  end
end

-- 总评档位名
local rank_names = {}
if type(L_GameTpl) == "table" then
  local gradeTpl = nil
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
        local nm = tostring(row.name or "")
        if #nm > 0 then rank_names[tostring(gid)] = nm end
      end
    end
  end
end
local fallback_ranks = { "F", "E", "D", "C", "B", "A", "S", "SS", "SSS" }
for lv = 1, 9 do
  local k = tostring(lv)
  if rank_names[k] == nil or rank_names[k] == "" then rank_names[k] = fallback_ranks[lv] end
end

-- 牧场与家园的驻扎：牧场的数据在家园的数据里，建筑的数据在建筑表里
local ranch_of, build_of, build_info = {}, {}, {}
-- 家园的数据读到了没有。这个名字是脚本自己的，不能留在游戏的里面。
local home_known = false
if type(L_HomeStore) == "table" then
  local okCs, cs = pcall(function() return L_HomeStore:getCsHomeStore() end)
  if okCs and cs ~= nil then
    local okB, dict = pcall(function() return cs:GetBuildDatas() end)
    if okB and dict ~= nil then
      local okE, e = pcall(function() return dict:GetEnumerator() end)
      if okE and e ~= nil then
        -- 建筑的数据读出来了，家园里驻扎的奇波是知道的。
        home_known = true
        while e:MoveNext() do
          local b = e.Current.Value
          local bid, blk, bgid = 0, 0, "0"
          pcall(function() bid = tonumber(b.buildId) or tonumber(b.build_id) or 0 end)
          pcall(function() blk = tonumber(b.blockId) or tonumber(b.block_id) or 0 end)
          pcall(function() bgid = tostring(b.guid or b.build_guid or "0") end)
          local info = { build_guid = bgid, build_id = bid, block_id = blk }
          if bgid ~= "0" and bgid ~= "" then build_info[bgid] = info end
          local okP, pg = pcall(function() return b.petGuid end)
          if okP and pg ~= nil and tostring(pg) ~= "0" then
            build_of[tostring(pg)] = info
          end
          local okS, sl = pcall(function() return b.stationedPetGuidList end)
          if okS and sl ~= nil then
            local okC, cnt = pcall(function() return sl.Count end)
            if okC and type(cnt) == "number" and cnt > 0 then
              for si = 0, cnt - 1 do
                local okI, spg = pcall(function() return sl[si] end)
                if okI and spg ~= nil and tostring(spg) ~= "0" then
                  build_of[tostring(spg)] = info
                end
              end
            end
          end
        end
        pcall(function() e:Dispose() end)
      end
    end
    local okR, rdict = pcall(function() return cs.HomeRanchDataDic end)
    if okR and rdict ~= nil then
      local okRE, re = pcall(function() return rdict:GetEnumerator() end)
      if okRE and re ~= nil then
        while re:MoveNext() do
          local rkv = re.Current
          local rd = rkv.Value
          local blk = tonumber(rkv.Key) or 0
          local okH, hg = pcall(function() return rd.harvestPetGuid end)
          if okH and hg ~= nil and tostring(hg) ~= "0" then
            ranch_of[tostring(hg)] = blk
          end
          local okPP, ppdict = pcall(function() return rd.productPets end)
          if okPP and ppdict ~= nil then
            local okPE, pe = pcall(function() return ppdict:GetEnumerator() end)
            if okPE and pe ~= nil then
              while pe:MoveNext() do
                local pinfo = pe.Current.Value
                local pguid = "0"
                for _, fk in ipairs({ "petGuid", "pet_guid", "guid", "PetGuid" }) do
                  local okG, gv = pcall(function() return pinfo[fk] end)
                  if okG and gv ~= nil and tostring(gv) ~= "0" then pguid = tostring(gv); break end
                end
                if pguid ~= "0" then ranch_of[pguid] = blk end
              end
              pcall(function() pe:Dispose() end)
            end
          end
        end
        pcall(function() re:Dispose() end)
      end
    end
  end
end

-- 小屋的名字
local box_names = {}
if type(L_PetStore) == "table" then
  local box_count = 0
  if type(L_PetStore.data) == "table" then
    box_count = tonumber(L_PetStore.data.petBoxNum) or 0
  end
  for bi = 1, box_count do
    local bname = nil
    local custom = (type(L_PetStore.data) == "table" and type(L_PetStore.data.petBoxCustomNameList) == "table")
      and L_PetStore.data.petBoxCustomNameList or nil
    if custom then
      local cn = custom[bi] or custom[tostring(bi)]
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
    -- The name of the house of the game, as it is written there, so
    -- it is written as the numbers of its characters.
    -- The name of the house of the game, as it is written there.  It is
    -- the data of the game and not a text of the plugin.
    -- 游戏数据：小屋的名字，必须与游戏里的写法逐字一致，改了会对不上。
    box_names[bi] = bname or ("奇波小屋" .. bi .. "号")
  end
end

-- 家园中心的奇波
--
-- 家园中心的那几只也要读到，读不到的时候，中心里的奇波也是空的。
local home_hub_set = {}
local home_hub_known = false
if type(L_HomeStore) == "table" then
  local okHub, hubList = pcall(function() return L_HomeStore:getHomeHubStationedPetGuidList() end)
  if okHub and hubList ~= nil then
    home_hub_known = true
    if type(hubList) == "table" then
      for _, hg in pairs(hubList) do
        if hg ~= nil and tostring(hg) ~= "0" then home_hub_set[tostring(hg)] = true end
      end
    else
      local okC, cnt = pcall(function() return hubList.Count end)
      if okC and type(cnt) == "number" and cnt > 0 then
        for hi = 0, cnt - 1 do
          local okI, hg = pcall(function() return hubList[hi] end)
          if okI and hg ~= nil and tostring(hg) ~= "0" then home_hub_set[tostring(hg)] = true end
        end
      end
    end
  end
end

-- 奇波本身
--
-- 管用的那个函数和管用的那个参数形式是记着的，在奇波之前。
local pets = {}
local grade_fn, grade_by_guid = nil, nil
-- 品质三个记号各记各的参数形式
local flash_form, color_form, special_form = nil, nil, nil
for pet_index, p in ipairs(raw_pets) do
  if type(p) == "table" then
    local guid = tostring(p.guid or "")
    local pid = tonumber(p.petId or p.id) or 0
    if tonumber(guid) and tonumber(guid) > 0 then
      -- 总评的档位：它和面板的值一起给，只有面板的函数给得出它
      --
      -- 管用的那个函数和管用的那个参数形式是记着的：每一只奇波都要问
      -- 一次，问八次和问一次是一样的答案，可是慢得多。
      local grade_rank = 0
      do
        local fn = grade_fn
        local by_guid = grade_by_guid
        if fn == nil or type(L_PetStore[fn]) ~= "function" then
          fn = nil
          by_guid = false
        end
        if fn ~= nil then
          local ok1, r1
          if by_guid then ok1, r1 = pcall(L_PetStore[fn], L_PetStore, p.guid)
          else ok1, r1 = pcall(L_PetStore[fn], L_PetStore, p) end
          if ok1 and type(r1) == "table" then
            local gr = tonumber(r1.gradeRank)
            if gr and gr > 0 then grade_rank = gr end
          end
        end
        if grade_rank == 0 then
          for _, fn_name in ipairs({ "getPetProperty", "getPetProperty_New", "getPetPropertyMap", "getPetOriginalProperty_New" }) do
            if grade_rank == 0 and type(L_PetStore[fn_name]) == "function" then
              local ok1, r1 = pcall(L_PetStore[fn_name], L_PetStore, p)
              local used_guid = false
              if not ok1 and p.guid then
                ok1, r1 = pcall(L_PetStore[fn_name], L_PetStore, p.guid)
                used_guid = true
              end
              if ok1 and type(r1) == "table" then
                local gr = tonumber(r1.gradeRank)
                if gr and gr > 0 then
                  grade_rank = gr
                  grade_fn = fn_name
                  grade_by_guid = used_guid
                end
              end
            end
          end
        end
      end

      -- 异色、闪光与星彩：游戏的仓库自己知道
      local special_val = tonumber(p.special) or 0
      local color_val = tonumber(p.color) or 0
      --
      -- 认不出品质的时候不能当它是普通的。游戏是允许放掉一只闪光的，
      -- 而认错了的闪光就跟着普通的奇波一起没了，找不回来。
      local is_flash, is_color, is_special = false, false, false
      -- 三个记号要是一个一个都知道，品质才是知道的。问不出来闪光，
      -- 却问出来了颜色，那只奇波还是可能是个闪光的。
      local flash_known, color_known, special_known = false, false, false
      -- 仓库里的奇波自己带着这三个记号。带着的时候品质是知道的，
      -- 不用去问仓库的行不行。
      if type(p.is_flash) == "boolean" then
        flash_known = true
        if p.is_flash then is_flash = true end
      end
      if type(p.is_color) == "boolean" then
        color_known = true
        if p.is_color then is_color = true end
      end
      if type(p.is_special) == "boolean" then
        special_known = true
        if p.is_special then is_special = true end
      end
      -- 品质也是一样的：管用的那个参数形式是记着的，记着的那个先试，
      -- 不行再试另一个。三个记号各记各的，因为它们不是同一个东西。
      --
      -- 一个形式答「不是」的时候不算数，要两个形式都答「不是」才算是
      -- 不是。这跟导出用的脚本是一个写法，不然记错了一次形式，闪光
      -- 就被读成普通的，跟着一块儿没了。
      local function ask_quality(fn_name, form)
        local order
        if form == false then order = { p, p.guid } else order = { p.guid, p } end
        local answered = false
        local used = form
        for _, arg in ipairs(order) do
          local ok, value = pcall(function() return L_PetStore[fn_name](L_PetStore, arg) end)
          if ok and type(value) == "boolean" then
            if not answered then
              answered = true
              used = (arg == p.guid) and true or false
            end
            if value == true then return true, answered, used end
          end
        end
        return false, answered, used
      end
      if not flash_known then
        local found, answered, used = ask_quality("getIsFlash", flash_form)
        is_flash = found
        flash_known = answered
        flash_form = used
      end
      if not color_known then
        local found, answered, used = ask_quality("getIsColor", color_form)
        is_color = found
        color_known = answered
        color_form = used
      end
      if not special_known then
        local found, answered, used = ask_quality("getIsSpecial", special_form)
        is_special = found
        special_known = answered
        special_form = used
      end
      -- 仓库自己的数据说得清楚的时候，那一个记号是知道的。
      if not flash_known and (special_val == 2 or special_val == 3) then
        flash_known = true
        is_flash = true
      end
      if not color_known and (color_val > 0 or special_val == 1 or special_val == 3) then
        color_known = true
        is_color = true
      end
      if not special_known and (special_val > 0 or color_val > 0 or is_flash or is_color) then
        special_known = true
        is_special = true
      end

      -- 资质
      local comp_raw = type(p.comprehension) == "table" and p.comprehension or nil
      if not comp_raw then
        local okCmp, cv = pcall(function() return L_PetStore:getPetComprehension(p) end)
        if okCmp and type(cv) == "table" then comp_raw = cv end
      end
      local comprehension = {}
      for _, c in pairs(comp_raw or {}) do
        if type(c) == "table" then
          comprehension[#comprehension + 1] = {
            level = tonumber(c.level) or 0,
            feed_fruit = c.feed_fruit == true,
          }
        end
      end

      -- 工种
      local labor_raw = type(p.laborInfoList) == "table" and p.laborInfoList or nil
      if not labor_raw then
        local okLb, lbv = pcall(function() return L_PetStore:getPetLaborInfoList(p) end)
        if okLb and type(lbv) == "table" then labor_raw = lbv end
      end
      local labor = {}
      for _, l in pairs(labor_raw or {}) do
        if type(l) == "table" then
          labor[#labor + 1] = {
            laborId = tonumber(l.laborId) or 0,
            laborGrade = tonumber(l.laborGrade) or 0,
          }
        end
      end

      -- 基因
      local genes = {}
      for _, g in pairs(p.gene_infos or {}) do
        if type(g) == "table" then
          genes[#genes + 1] = {
            gene_id = tonumber(g.gene_id) or 0,
            pos = tonumber(g.pos) or 0,
          }
        end
      end

      -- 天赋
      local talent_raw = type(p.talent_id) == "table" and p.talent_id or nil
      if not talent_raw then
        local okTl, tlv = pcall(function() return L_PetStore:getPetTalentIdList(p) end)
        if okTl and type(tlv) == "table" then talent_raw = tlv end
      end
      local talents = {}
      for _, t in pairs(talent_raw or {}) do
        if tonumber(t) then talents[#talents + 1] = tonumber(t) end
      end

      -- 小屋：盒子编号的前两位是小屋的编号，后两位是格位
      local box_raw = tonumber(p.box_id) or 0
      local box_idx = (box_raw > 0) and math.floor(box_raw / 100) or 0
      local box_name = (box_idx > 0 and box_names[box_idx]) or ""

      -- 家园与牧场
      -- 建筑里驻扎的奇波是家园里的奇波。  建筑的数据来自建筑表，游戏的
      -- 函数 getWorkBuildingGuid 对不在建筑里的奇波也给得出一个数，所以
      -- 它只用来找建筑，真正的编号是从建筑表里来的。
      local work_build_id = 0
      local work_guid = "0"
      local bi = build_of[guid]
      if bi then
        work_guid = bi.build_guid or "0"
      else
        local okW, wg = pcall(function() return L_PetStore:getWorkBuildingGuid(p.guid) end)
        if not okW or wg == nil or tostring(wg) == "0" then
          okW, wg = pcall(function() return L_PetStore:getWorkBuildingGuid(p) end)
        end
        if okW and wg ~= nil and tostring(wg) ~= "0" then work_guid = tostring(wg) end
      end
      local binfo = build_info[work_guid]
      if binfo then work_build_id = binfo.build_id or 0 end
      local work_status = tonumber(p.work_status) or 0
      local in_home_hub = home_hub_set[guid] == true or work_status == 7

      -- 坐骑的速度
      local mount_speed = 0
      if type(L_MountManager) == "table" and type(L_MountManager.getMountSpeed) == "function" then
        local okMs, ms = pcall(function() return L_MountManager:getMountSpeed(p.guid) end)
        if (not okMs or type(ms) ~= "number" or ms <= 0) then
          okMs, ms = pcall(function() return L_MountManager:getMountSpeed(p) end)
        end
        if okMs and type(ms) == "number" and ms > 0 then mount_speed = ms end
      end

      -- 品质是不是特殊：仓库自己的 special 与 color 就够了。游戏里
      -- 特殊的那几只，正是 special 与 color 不是零的那几只，一只不差。
      -- 问不出来的时候才是不知道，而不知道的奇波不能放：游戏是允许
      -- 放掉一只闪光的，认错了的闪光就跟着普通的奇波一起没了。
      local raw_quality_known =
          (type(p.special) == "number") and (type(p.color) == "number")
      local special_any = (special_val > 0) or (color_val > 0) or
                           is_flash or is_color or is_special
      local all_answered = flash_known and color_known and special_known
      local quality_is_known = raw_quality_known or all_answered or special_any
      -- 家园读不到的时候不是不放的理由：家园里干活的奇波，游戏自己
      -- 会不肯放，而放掉了也只是那只奇波不干活了，它还在。
      -- 读不到这件事写进日志。
      local uncertain = not quality_is_known

      pets[#pets + 1] = {
        -- The id of a pet is sixty-four bits and it must not go through a
        -- float, for the id of the game and the id here have to be the
        -- same word for word.  It is given as a text, as the game gives it.
        guid = guid,
        uncertain = uncertain,
        pet_id = pid,
        name = tostring(p.pet_name or ""),
        lv = tonumber(p.lv or p.base_lv) or 0,
        grade = tonumber(p.grade) or 0,
        grade_rank = grade_rank,
        catch_lv = tonumber(p.catchLevel) or 0,
        favor_lv = tonumber(p.favor_lv) or 0,
        hero_id = (p.hero_id ~= nil and tostring(p.hero_id) ~= "0") and tostring(p.hero_id) or "0",
        is_lock = p.is_lock == true,
        is_color = is_color,
        is_flash = is_flash,
        is_special = is_special,
        special = special_val,
        can_not_release = p.canNotRelease == true,
        mount_speed = mount_speed,
        speed = tonumber(p.speed) or 0,
        mount_roulette_pos = tonumber(p.roulette_pos) or 0,
        box_name = box_name,
        ranch_block_id = ranch_of[guid] or 0,
        work_build_id = work_build_id,
        -- The id of a building is sixty-four bits as well, and it is given
        -- as a text for the same reason.
        show_build_guid = tostring(p.show_build_guid or "0"),
        in_home_hub = in_home_hub,
        pet_talent_id = tonumber(p.petTalentId) or 0,
        comprehension = comprehension,
        labor_info = labor,
        genes = genes,
        talent_ids = talents,
      }
    end
  end
  if pet_index % 60 == 0 then coroutine.yield("more") end
end

local okCurrent, current = pcall(function() return tostring(L_PlayerStore:getPlayerId()) end)
if not okCurrent or current ~= owner then return "account-changed" end
package.loaded["__cabbird_home_inventory_release_owner"] = owner

local out = {}
out[#out + 1] = "{"
out[#out + 1] = '  "pets": ' .. json_val(pets) .. ','
out[#out + 1] = '  "gene_rarity": ' .. json_val(gene_rarity) .. ','
out[#out + 1] = '  "talent_names": ' .. json_val(talent_names) .. ','
out[#out + 1] = '  "talent_level": ' .. json_val(talent_level) .. ','
out[#out + 1] = '  "labor_names": ' .. json_val(labor_names) .. ','
out[#out + 1] = '  "rank_names": ' .. json_val(rank_names) .. ','
-- 家园的数据读到了没有。读不到的时候，驻扎在家的奇波是看不出来的，
-- 而放掉它们不碍着什么，所以这件事是写进日志的，不是挡住的。
out[#out + 1] = '  "home_read": ' .. ((home_known and home_hub_known) and "true" or "false")
out[#out + 1] = "}"
return table.concat(out, "\n")
  end)
  package.loaded[KEY] = scan
end
local ok, value = coroutine.resume(scan)
if not ok or coroutine.status(scan) == "dead" then package.loaded[KEY] = nil end
if not ok then error(value) end
return value
