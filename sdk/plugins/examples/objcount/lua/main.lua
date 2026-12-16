-- 物编统计：示范插件 SDK 的常用写法。
--   操作（operators）：进命令面板，也可以放进“插件”菜单和开放的右键菜单；
--   面板（panels）：draw(layout, ctx) 每次重画整个面板，prop 绑定本插件的设置；
--   事件（events）：开图、保存后刷新；
--   设置（settings）：只在 plugins/settings/objcount/ 下。
local count = require("count")

local last = {}       -- 上次统计的结果：kind -> 个数
local lastError = nil

local function refresh()
  lastError = nil
  local kinds = count.kinds
  if not audastra.settings.get("allKinds") then kinds = { "unit", "item", "ability" } end
  last = {}
  for _, kind in ipairs(kinds) do
    local n, err = count.custom(kind)
    if not n then lastError = err; break end
    last[kind] = n
  end
end

audastra.operators.register{
  id = "refresh",
  title = "刷新物编统计",
  description = "重新统计自定义对象的个数",
  menus = { "menus.plugins" },
  execute = function(ctx)
    refresh()
    if lastError then
      audastra.notify{ level = "warning", title = "统计失败", text = lastError }
    end
    return last
  end,
}

-- 物体页对象列表的右键菜单：上下文里有 object_type、object_id、custom。
audastra.operators.register{
  id = "show-id",
  title = "在日志里记下这个对象",
  menus = { { slot = "contextMenus.objects.item", group = "references", order = 900 } },
  poll = function(ctx) return ctx.object_id ~= nil and ctx.object_id ~= "" end,
  execute = function(ctx)
    audastra.log(string.format("%s %s（自定义：%s）", tostring(ctx.object_type), tostring(ctx.object_id), tostring(ctx.custom)))
  end,
}

audastra.panels.register{
  id = "summary",
  title = "物编统计",
  side = "right",
  redrawOn = { "map.opened", "map.saved" },
  draw = function(layout, ctx)
    layout:label("自定义对象个数", { style = "heading" })
    if lastError then
      layout:label(lastError, { style = "muted" })
    elseif next(last) == nil then
      layout:label("还没有统计。", { style = "muted" })
    else
      local box = layout:box{ title = "当前地图" }
      for _, kind in ipairs(count.kinds) do
        if last[kind] then box:label(count.names[kind] .. "：" .. tostring(last[kind])) end
      end
    end
    local row = layout:row()
    row:button{ operator = "refresh", text = "刷新" }
    layout:prop{ key = "allKinds", type = "bool", text = "统计全部七类", default = false }
  end,
}

audastra.events.on("map.opened", function(payload) refresh() end)
audastra.events.on("map.saved", function(payload) refresh() end)

-- 清单里声明的处理函数：contributes.commands 的 countUnits，contributes.mcpTools 的 countTool。
-- Agent 工具的参数按 tools/count.json 传进来，返回的表就是工具结果。
return {
  countTool = function(args)
    local n, err = count.custom(args.kind)
    if not n then error(err) end
    return { kind = args.kind, custom = n }
  end,
  countUnits = function(ctx)
    local n, err = count.custom("unit")
    if not n then error(err) end
    audastra.notify{ title = "自定义单位", text = tostring(n) .. " 个" }
    return { units = n }
  end,
}
