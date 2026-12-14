-- 第 2 课：创建单位
-- 物体的四字码在 JASS 里写作 'hfoo'，在 Lua 里推荐转成大端整数（1751543663）或直接写整数。
-- 注意：不要在运行时 Lua 脚本里写 |hfoo|，YDWE 和对战平台的 Lua 引擎不认这种写法。

local jass = require "jass.common"

local M = {}

local function rawcode(code)
    local a, b, c, d = code:byte(1, 4)
    return ((a * 256 + b) * 256 + c) * 256 + d
end

local footman = rawcode("hfoo")

function M.spawn(player)
    -- 在玩家开始点附近创建一个步兵，面向 270 度。
    local start = jass.GetPlayerStartLocation(player)
    local x = jass.GetStartLocationX(start)
    local y = jass.GetStartLocationY(start)
    local unit = jass.CreateUnit(player, footman, x + 128, y, 270)
    jass.DisplayTimedTextToPlayer(player, 0, 0, 10, "创建了 " .. jass.GetUnitName(unit) .. "（四字码 'hfoo' = " .. footman .. "）")
    return unit
end

return M
