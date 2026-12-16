-- WarVK 受管初始化段（JASS）。编辑器保存、测试运行、code.check、CLI 和独立 MCP 生成脚本时都调这里。
-- 两步：phase = "prepare" 只回答要不要这一段、要不要地形地面、Lua 图拒绝；phase = "emit" 写出各锚点的行
-- （行里的缩进每级 4 个空格，编辑器照写）。设置是 audastra\warvk.ini 解析、核对过的值（WarVKMapSettingsJson）。
local commands = require("warvk.commands")
local quote = audastra.format.jassString

local M = {}

-- 和编辑器之间按 JSON 交接，只能放 UTF-8。天空模型路径不是 UTF-8 时（手改过 ini 的图），设置里给的是 skyModelHex：
-- 还原成原字节，和 0.5 一样原样写进 SetSkyModel 的 JASS 字符串；这样的行交回编辑器时写成 { hex = … }。
local function fromHex(hex)
  return (hex:gsub("%x%x", function(pair) return string.char(tonumber(pair, 16)) end))
end

local function toHex(text)
  return (text:gsub(".", function(c) return string.format("%02x", c:byte()) end))
end

-- subsystem：问题列表里的分组，沿用编辑器原先的名字（MapData.WarVK 设置本身的问题、Script.Map 写不出段、
-- Script.Build 目标不支持）。
local function problem(list, severity, code, message, member, subsystem)
  list[#list + 1] = { severity = severity, code = code, message = message, member = member, subsystem = subsystem or "MapData.WarVK" }
end

local function initFunction(s, ground, member, diagnostics, checks)
  local lines = {}
  local depth = 0
  local function line(text)
    local full = text == "" and "" or string.rep("    ", depth) .. text
    lines[#lines + 1] = utf8.len(full) and full or { hex = toHex(full) }
  end
  local settingCommands = commands.settingCommands(s)
  local cloudSea
  if s.cloudSea then
    if not ground then
      problem(diagnostics, "error", "WARVK_CLOUD_SEA_TERRAIN",
        "设了云海但读不到地图地形（war3map.w3e），无法确定云海范围；未写出任何 WarVK 指令。", member, "Script.Map")
      return {}
    end
    local box, code, message = commands.cloudSeaBox(s.cloudSea, ground)
    if not box then
      problem(diagnostics, "error", code, message, member)
      return {}
    end
    cloudSea = commands.cloudSeaQuery(box)
  end
  for _, warning in ipairs(commands.warnings(s)) do problem(diagnostics, "warning", warning.code, warning.message, member) end
  -- 体积光打开后雾盒归体积光，云海会变成整图体积雾。受管段写在自定义代码与触发器之后，编辑器在写这一段前
  -- 查已写出的正文里有没有 volumetric.setEnabled；只查字面文本，拼接出的指令串和导入的脚本库查不到。
  if cloudSea then
    checks[#checks + 1] = { anchor = "functions", contains = "volumetric.setEnabled", severity = "warning",
      code = "WARVK_CLOUD_SEA_VOLUMETRIC", member = member, subsystem = "MapData.WarVK",
      message = "地图脚本里出现 volumetric.setEnabled：体积光打开后，云海雾盒归体积光，会变成覆盖整图、密度等于覆盖度的体积雾，"
        .. "不再是云海。只检查自定义脚本和触发器里的字面文本。" }
  end
  local timer = s.timing == "timer"
  local lastError = quote(commands.lastErrorQuery)
  line("//===========================================================================")
  line("// Audastra managed: WarVK render settings (Map Settings > WarVK). Rewritten on every save.")
  line("function AudastraWarVKInit takes nothing returns nothing")
  depth = depth + 1
  -- 点光：create 的返回值（WarVK 公开 id，失败为 0）存进局部变量，大于 0 才发引用它的命令。
  local lights = #s.pointLights > 0
  local lightConfig = lights and s.pointShadow ~= nil
  if lights then line("local integer audastraLight = 0") end
  if lightConfig then line("local boolean audastraLightConfig = false") end
  line("set AudastraWarVKProtocol = GetLocalizedHotkey( " .. quote(commands.protocolQuery) .. " )")
  for i, command in ipairs(settingCommands) do
    line("call Preloader( " .. quote(command) .. " )")
    line("set AudastraWarVKErrors[" .. (i - 1) .. "] = GetLocalizedHotkey( " .. lastError .. " )")
  end
  -- 云海：返回雾盒 id 的查询，照常记录结果码；不写 volumetric.setEnabled。
  if cloudSea then
    line("set AudastraWarVKCloudSea = GetLocalizedHotkey( " .. quote(cloudSea) .. " )")
    line("set AudastraWarVKErrors[" .. #settingCommands .. "] = GetLocalizedHotkey( " .. lastError .. " )")
  end
  -- 点光：返回 WarVK id 的查询（文本与联动发的逐字相同），照常记录结果码；返回的 id 只在本函数内用。
  -- 写了点光阴影设置时，第一盏建成的灯之后发 setShadowConfig（全图只发一次）；勾了投影的灯发 setShadowEnabled。
  -- 灯没建成时不发，对应的结果码槽位留 0。槽位按写出位置固定编号。
  local errorIndex = #settingCommands + (cloudSea and 1 or 0)
  local function recordError()
    line("set AudastraWarVKErrors[" .. errorIndex .. "] = GetLocalizedHotkey( " .. lastError .. " )")
    errorIndex = errorIndex + 1
  end
  local function preload(command)
    line("call Preloader( " .. quote(command.head) .. " + I2S(audastraLight) + " .. quote(command.tail) .. " )")
    recordError()
  end
  for _, light in ipairs(s.pointLights) do
    line("set audastraLight = GetLocalizedHotkey( " .. quote(commands.lightCreate(light)) .. " )")
    recordError()
    if lightConfig or light.castsShadow then
      line("if audastraLight > 0 then")
      depth = depth + 1
      if lightConfig then
        line("if not audastraLightConfig then")
        depth = depth + 1
        preload(commands.shadowConfig(s.pointShadow))
        line("set audastraLightConfig = true")
        depth = depth - 1
        line("endif")
      end
      if light.castsShadow then preload(commands.lightShadow(true)) end
      depth = depth - 1
      line("endif")
    end
  end
  if s.skyModel then line("call SetSkyModel( " .. quote(s.skyModel) .. " )") end
  if timer then line("call DestroyTimer( GetExpiredTimer() )") end
  depth = depth - 1
  line("endfunction")
  line("")
  return lines
end

function M.run(input)
  local s = input.settings
  if s.skyModelHex then s.skyModel = fromHex(s.skyModelHex) end
  local result = { diagnostics = {}, omittedObjects = 0 }
  -- 联动测试的副本：点光交给联动建，副本里不建（设置类指令照写）。
  if input.omitObjects then
    result.omittedObjects = #s.pointLights
    s.pointLights = {}
  end
  result.section = commands.hasCommands(s)
  if not result.section then return result end
  result.needs = { terrainGround = s.cloudSea ~= nil }
  if input.phase == "prepare" then
    if input.target == "lua" then
      problem(result.diagnostics, "error", "WARVK_LUA_UNSUPPORTED",
        "Lua 地图暂不支持写出 WarVK 初始化指令；请清空 地图设置 → WarVK 后再保存，或改用 JASS 地图。", nil, "Script.Build")
    end
    return result
  end
  local globals = {
    "integer                 AudastraWarVKProtocol      = 0",
    "integer array           AudastraWarVKErrors",
  }
  -- 云海雾盒 id（localFog.createBox 的返回值）；WarVK 未接管或旧宿主为 0。
  if s.cloudSea then globals[#globals + 1] = "integer                 AudastraWarVKCloudSea      = 0" end
  local checks = {}
  local ok, functions = pcall(initFunction, s, input.terrainGround, input.member, result.diagnostics, checks)
  if not ok then
    if type(functions) == "table" and functions.warvkNumber then
      problem(result.diagnostics, "error", "WARVK_SETTINGS_NUMBER", "WarVK 设置里有写不出的数（" .. functions.warvkNumber
        .. "）；未写出任何 WarVK 指令，请在 地图设置 → WarVK 中修正。", input.member, "Script.Map")
      functions = {}
    else
      error(functions, 0)
    end
  end
  result.anchors = {
    globals = globals,
    functions = functions,
    -- 原版镜头控制器在初始化完成后才可用：默认在 0 秒单次计时器里执行受管指令。
    main_begin = s.timing == "main" and { "call AudastraWarVKInit(  )" } or {},
    main_end = s.timing == "timer" and { "call TimerStart( CreateTimer(), 0.0, false, function AudastraWarVKInit )" } or {},
  }
  result.textChecks = checks
  return result
end

return M
