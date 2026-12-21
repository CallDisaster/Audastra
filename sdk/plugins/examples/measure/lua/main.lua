-- 测距：示范工具条按钮（menus 写 world.toolbar）、先点选再执行的操作（pick）和世界页标记（audastra.world.set_markers）。
--   标记只画在编辑器里，不写进地图；换地图时编辑器自己清掉，这里把记下的点也清掉。

local points = {}  -- { {x, y}, ... }，世界坐标

local function redraw()
  local markers = {}
  for _, p in ipairs(points) do
    markers[#markers + 1] = { kind = "cross", x = p.x, y = p.y, radius = 48, color = "#ffb454" }
  end
  if #points >= 2 then markers[#markers + 1] = { kind = "line", points = points, color = "#ffb454" } end
  local ok, err = audastra.world.set_markers(markers)
  if not ok then audastra.log("warning", err) end
end

local function length()
  local total = 0
  for i = 2, #points do
    local dx, dy = points[i].x - points[i - 1].x, points[i].y - points[i - 1].y
    total = total + math.sqrt(dx * dx + dy * dy)
  end
  return total
end

local function clear()
  points = {}
  redraw()
end

audastra.operators.register{
  id = "add",
  title = "测距",
  description = "在地面上依次点选，算出折线的总长；按 Esc 结束",
  menus = { "world.toolbar" },
  pick = { kinds = { "point" }, hint = "下一个测量点", keep = true },
  execute = function(ctx)
    points[#points + 1] = { x = ctx.pick.x, y = ctx.pick.y }
    redraw()
    if #points >= 2 then
      audastra.notify{ level = "info", title = "测距", text = string.format("%d 个点，总长 %.0f", #points, length()) }
    end
    return { count = #points, length = length() }
  end,
}

audastra.operators.register{
  id = "clear",
  title = "清除测距",
  menus = { { slot = "world.toolbar", order = 10 } },
  poll = function() return #points > 0 end,
  execute = clear,
}

audastra.events.on("map.opened", clear)
