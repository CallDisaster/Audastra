-- 统计一类物编里自定义对象的个数：只用 objects_list 工具（查询档，需要 map.read 权限）。
local M = {}

M.kinds = { "unit", "item", "ability", "buff", "destructable", "doodad", "upgrade" }
M.names = {
  unit = "单位", item = "物品", ability = "技能", buff = "魔法效果",
  destructable = "可破坏物", doodad = "装饰物", upgrade = "科技",
}

-- 返回个数；地图没打开或工具出错时返回 nil 和原因。
function M.custom(kind)
  local result, err = audastra.tools.call("objects_list", { kind = kind, scope = "custom", page = { limit = 1 } })
  if not result then return nil, err end
  return result.total
end

return M
