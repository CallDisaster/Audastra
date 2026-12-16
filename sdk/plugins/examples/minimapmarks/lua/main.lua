-- 小地图图标：示范放进世界页的面板（host = "world"）、画布、列表和分页读取编辑器工具。
--   数据来自 editor_query_minimap_markers：每页最多 256 条，坐标是小地图图片上的像素（0..255，左上角为原点）。
--   这个工具要地图身份：先调 editor_state 拿 binding_token，每页都带上。
--   读取放在操作和事件里，draw 只读 marks。

local marks = {}      -- { {row, type, x, y, color, origin}, ... }
local lastError = nil
local selected = nil  -- 选中的行号（工具结果里的 row）

local typeNames = { [0] = "金矿", [1] = "中立建筑", [2] = "玩家起始点" }
local originNames = { generated = "自动", author = "手动", legacy = "旧图保留" }

local function refresh()
  lastError = nil
  marks = {}
  local state, stateErr = audastra.tools.call("editor_state", {})
  if not state then
    lastError = stateErr
    return
  end
  local offset = 0
  while true do
    local result, err = audastra.tools.call("editor_query_minimap_markers", { binding_token = state.binding_token, offset = offset })
    if not result then
      lastError = err
      marks = {}
      return
    end
    for _, r in ipairs(result.rows) do
      local b = r.bgra  -- 蓝、绿、红、不透明度
      marks[#marks + 1] = { row = r.row, type = r.type, x = r.x, y = r.y, origin = r.origin,
        color = string.format("#%02x%02x%02x", b[3], b[2], b[1]) }
    end
    if result.next_offset <= offset or result.next_offset >= result.count then break end
    offset = result.next_offset
  end
  if selected and not marks[selected + 1] then selected = nil end
end

local function describe(m)
  return string.format("%s  (%d, %d)  %s", typeNames[m.type] or ("类型 " .. tostring(m.type)), m.x, m.y,
    originNames[m.origin] or tostring(m.origin))
end

audastra.operators.register{
  id = "refresh",
  title = "刷新小地图图标",
  execute = function(ctx)
    refresh()
    if lastError then audastra.notify{ level = "warning", title = "读取小地图图标失败", text = lastError } end
    return #marks
  end,
}

-- 画布点击：ctx.args 里有 x、y 和点中的矩形的 id（这里用行号）；列表双击：ctx.args 是行上写的 args。
audastra.operators.register{
  id = "pick",
  title = "选中小地图图标",
  execute = function(ctx)
    local args = ctx.args or {}
    if args.id ~= nil then selected = args.id
    elseif args.row ~= nil then selected = args.row
    else selected = nil end
    return selected
  end,
}

audastra.panels.register{
  id = "map",
  title = "小地图图标",
  host = "world",   -- 放进世界页的停靠区（只有左右两侧）
  side = "right",
  redrawOn = { "map.opened", "map.saved" },
  draw = function(layout, ctx)
    if lastError then layout:label(lastError, { style = "muted" }) end
    local shapes = { { kind = "rect", x = 0, y = 0, w = 256, h = 256, stroke = "#5a5f66", width = 1 } }
    for _, m in ipairs(marks) do
      local half = (m.row == selected) and 5 or 3
      shapes[#shapes + 1] = { kind = "rect", id = m.row, x = m.x - half, y = m.y - half, w = half * 2, h = half * 2,
        fill = m.color, stroke = (m.row == selected) and "#ffffff" or "#000000", width = 1 }
    end
    layout:canvas{ width = 256, height = 256, background = "#1e2024", shapes = shapes, operator = "pick" }
    if selected and marks[selected + 1] then
      layout:label("选中：" .. describe(marks[selected + 1]))
    end
    local rows = {}
    for _, m in ipairs(marks) do rows[#rows + 1] = { text = describe(m), operator = "pick", args = { row = m.row } } end
    layout:label(string.format("%d 个图标", #marks), { style = "muted" })
    layout:list{ rows = rows, height = 160 }
    layout:row():button{ operator = "refresh", text = "刷新" }
  end,
}

audastra.events.on("map.opened", function(payload) refresh() end)
audastra.events.on("map.saved", function(payload) refresh() end)

return {}
