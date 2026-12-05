function mod.on_start(ctx)
  step = 0
  elapsed = 0
  last_summary = ""
  last_inv = nil
  last_pet = nil
  export_count = 0
  ctx.report("waiting_world", "等待进入大世界自动导出背包、种子仓与奇波数据...")
end

local function export_failed(ctx, message)
  step = 4
  ctx.report("failed", message)
end

local function write_export(ctx, uid, name, value)
  return pcall(function()
    if uid then ctx.write_state(uid .. "/" .. name, value) end
    ctx.write_state(name, value)
  end)
end

function mod.on_tick(ctx, dt)
  if not ctx.world_ready() then return end

  local auto_on = ctx.setting("auto_refresh", false)
  local interval = ctx.setting("refresh_sec", 10)
  if type(interval) ~= "number" or interval < 5 then interval = 10 end

  if step >= 4 then
    if not auto_on then return end
    elapsed = elapsed + math.min(dt or 0, 1)
    if elapsed < interval then return end
    elapsed = 0
    step = 0
  end

  local g = ctx.game
  local lm = g.find("Lens.Framework.Managers", "LuaManager")
  if not lm then
    export_failed(ctx, "未找到 LuaManager")
    return
  end

  local ok_started, started = pcall(g.invoke, lm, "IsLuaStarted", {})
  if not ok_started or not started then return end

  if step == 0 then
    local ok, arr = pcall(g.invoke, lm, "DoString", { "System.String" }, XLUA_EXPORT)
    if not ok or not arr then
      export_failed(ctx, "背包导出失败: " .. tostring(arr))
      return
    end
    local ok_val, res = pcall(g.invoke, arr, "GetValue", { "System.Int32" }, 0)
    if not ok_val or type(res) ~= "string" or #res == 0 then
      export_failed(ctx, "读取背包结果失败: " .. tostring(res))
      return
    end
    local uid = res:match('"player_uid":%s*"([%w_%-]+)"')
    if res ~= last_inv then
      local ok_write, failure = write_export(ctx, uid, "inventory.json", res)
      if not ok_write then
        export_failed(ctx, "保存背包数据失败: " .. tostring(failure))
        return
      end
      last_inv = res
    end
    local item_cnt = res:match('"item_count":%s*(%d+)') or "?"
    local sw_cnt = res:match('"seed_warehouse_count":%s*(%d+)') or "?"
    local uid_tip = uid and ("UID " .. uid .. " · ") or ""
    last_summary = uid_tip .. "道具 " .. item_cnt .. " 种（种子仓 " .. sw_cnt .. "）"
    step = 1
    return
  end

  if step == 1 then
    local ok, arr = pcall(g.invoke, lm, "DoString", { "System.String" }, XLUA_PET_INIT)
    if not ok or not arr then
      export_failed(ctx, "奇波初始化失败: " .. tostring(arr))
      return
    end
    local ok_val, res = pcall(g.invoke, arr, "GetValue", { "System.Int32" }, 0)
    if not ok_val or res ~= "ready" then
      export_failed(ctx, "奇波初始化失败: " .. tostring(res))
      return
    end
    step = 2
    return
  end

  if step == 2 then
    local ok, arr = pcall(g.invoke, lm, "DoString", { "System.String" }, XLUA_PET_BATCH)
    if not ok or not arr then
      export_failed(ctx, "奇波分批读取失败: " .. tostring(arr))
      return
    end
    local ok_val, res = pcall(g.invoke, arr, "GetValue", { "System.Int32" }, 0)
    if not ok_val or (res ~= "done" and res ~= "more") then
      export_failed(ctx, "奇波分批读取失败: " .. tostring(res))
    elseif res == "done" then
      step = 3
    end
    return
  end

  if step == 3 then
    local ok, arr = pcall(g.invoke, lm, "DoString", { "System.String" }, XLUA_PET_FINISH)
    if not ok or not arr then
      export_failed(ctx, "奇波导出失败: " .. tostring(arr))
      return
    end
    local ok_val, res = pcall(g.invoke, arr, "GetValue", { "System.Int32" }, 0)
    if not ok_val or type(res) ~= "string" or #res == 0 then
      export_failed(ctx, "读取奇波导出结果失败: " .. tostring(res))
      return
    end
    local pet_cnt = res:match('"total_pets":%s*(%d+)') or "?"
    if res ~= last_pet then
      local uid = res:match('"player_uid":%s*"([%w_%-]+)"')
      local ok_write, failure = write_export(ctx, uid, "pets.json", res)
      if not ok_write then
        export_failed(ctx, "保存奇波数据失败: " .. tostring(failure))
        return
      end
      last_pet = res
      export_count = export_count + 1
      ctx.log("synced #" .. export_count .. " " .. last_summary .. " pets=" .. pet_cnt)
    end
    local sp_cnt = res:match('"unique_species":%s*(%d+)') or "?"
    local mode_tip = auto_on and (" · 每 " .. interval .. "s 自动同步") or " · 仅单次导出"
    ctx.report("active", last_summary .. " · 奇波 " .. pet_cnt .. " 只（" .. sp_cnt .. " 种）" .. mode_tip)
    step = 4
  end
end

function mod.on_stop(ctx)
  step = 4
  return true
end

return mod
