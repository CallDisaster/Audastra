-- WarVK 地图设置 → WarVK 命令文字（warvk:v1;…）。编辑器解析、核对过设置再交来（带类型的值），这里只拼命令。
-- 数字一律用编辑器的写法：普通数是最短往返定点（audastra.format.shortest），方向分量 6 位、
-- 点光和云海盒 3 位定点（audastra.format.fixed）。存图初始化、测试联动和 map_warvk_get 用的都是这一份。
local format = audastra.format

local M = {}

M.protocolQuery = "warvk:v1;system.protocolVersion"
M.lastErrorQuery = "warvk:v1;system.lastErrorCode"

local kDegrees = math.pi / 180
local kCloudSeaSizeMin, kCloudSeaSizeMax, kCloudSeaSizeScale = 4096, 200000, 1.5
local kCloudSeaGroundMargin, kCloudSeaFeather = 100, 0.15
local kCoordinateMax = 1000000

-- 写不出来的数（设置核对过，不该出现）当作设置错误，整段不写。
local function written(text, why)
  if text == nil then error({ warvkNumber = why or "写不出这个数" }, 0) end
  return text
end
local function number(x) return written(format.shortest(x)) end
local function component(x) return written(format.fixed(x, 6)) end
local function meters(x) return written(format.fixed(x, 3)) end
local function integer(x) return string.format("%d", x) end
M.number, M.meters = number, meters

local function effective(switch, implied)
  if switch ~= nil then return switch end
  if implied ~= nil then return false end
  return nil
end

-- 有没有要写的命令（HasCommands）。只有点光阴影设置、没有灯时不算。
function M.hasCommands(s)
  return s.cameraLimits ~= nil or #s.farDoodadTypes > 0 or s.skyModel ~= nil or s.skyModelHex ~= nil or s.sunDirection ~= nil
    or s.sunColor ~= nil or s.celestialMotion ~= nil or s.timeColorGrading ~= nil or s.cloudSea ~= nil
    or #s.pointLights > 0
end

-- 全局设置命令，按固定顺序（WarVKInitCommands）。
function M.settingCommands(s)
  local out = {}
  if s.cameraLimits then
    out[#out + 1] = "warvk:v1;camera.setLimits;r:" .. number(s.cameraLimits.maxDistance) .. ";r:" .. number(s.cameraLimits.nearClip)
  end
  if #s.farDoodadTypes > 0 then
    out[#out + 1] = "warvk:v1;doodad.setFarTypes;s:" .. table.concat(s.farDoodadTypes, ",")
  end
  local motion = effective(s.celestialMotion, s.sunDirection)
  if motion ~= nil then
    out[#out + 1] = "warvk:v1;lightingCycle.setCelestialMotionEnabled;b:" .. (motion and "1" or "0")
  end
  local grading = effective(s.timeColorGrading, s.sunColor)
  if grading ~= nil then
    out[#out + 1] = "warvk:v1;lightingCycle.setTimeColorGradingEnabled;b:" .. (grading and "1" or "0")
  end
  if s.sunDirection then
    local azimuth, elevation = s.sunDirection.azimuth * kDegrees, s.sunDirection.elevation * kDegrees
    local x = -math.cos(elevation) * math.cos(azimuth)
    local y = -math.cos(elevation) * math.sin(azimuth)
    local z = -math.sin(elevation)
    out[#out + 1] = "warvk:v1;sun.setDirection;r:" .. component(x) .. ";r:" .. component(y) .. ";r:" .. component(z)
  end
  if s.sunColor then
    local sun = s.sunColor
    out[#out + 1] = "warvk:v1;sun.setColorIntensity;r:" .. number(sun.red) .. ";r:" .. number(sun.green) .. ";r:"
      .. number(sun.blue) .. ";r:" .. number(sun.intensity)
  end
  return out
end

-- 点光的五条命令。引用灯的命令带编辑器 id（d:<id>，id 是十进制文字）；create 返回 WarVK 自己的公开 id。
function M.lightCreate(light)
  return "warvk:v1;pointLight.create;r:" .. meters(light.x) .. ";r:" .. meters(light.y) .. ";r:" .. meters(light.z)
    .. ";r:" .. meters(light.radius) .. ";r:" .. meters(light.red) .. ";r:" .. meters(light.green) .. ";r:"
    .. meters(light.blue) .. ";r:" .. meters(light.intensity)
end
function M.lightPosition(light)
  return "warvk:v1;pointLight.setPosition;d:" .. light.id .. ";r:" .. meters(light.x) .. ";r:" .. meters(light.y)
    .. ";r:" .. meters(light.z)
end
function M.lightColor(light)
  return "warvk:v1;pointLight.setColorIntensity;d:" .. light.id .. ";r:" .. meters(light.red) .. ";r:"
    .. meters(light.green) .. ";r:" .. meters(light.blue) .. ";r:" .. meters(light.intensity)
end
function M.lightRadius(light)
  return "warvk:v1;pointLight.setRadius;d:" .. light.id .. ";r:" .. meters(light.radius)
end
function M.lightDestroy(id) return "warvk:v1;pointLight.destroy;d:" .. id end

-- 引用灯的命令分成灯 id 前后两半：存图时中间接 JASS 的 I2S(audastraLight)，联动时接 WarVK 返回的 id。
function M.shadowConfig(config)
  return { head = "warvk:v1;pointLight.setShadowConfig;d:", tail = ";i:" .. integer(config.resolution) .. ";r:" .. meters(config.bias) }
end
function M.lightShadow(castsShadow)
  return { head = "warvk:v1;pointLight.setShadowEnabled;d:", tail = castsShadow and ";b:1" or ";b:0" }
end

-- 云海盒：按地图地面求中心和尺寸（WarVKCloudSeaBoxFor）。失败返回 nil 和一条问题（码、文字）。
function M.cloudSeaBox(sea, ground)
  local function size(extent)
    local value = extent * kCloudSeaSizeScale
    if value < kCloudSeaSizeMin then return kCloudSeaSizeMin end
    if kCloudSeaSizeMax < value then return kCloudSeaSizeMax end
    return value
  end
  local box = {}
  box.centerX = (ground.west + ground.east) / 2
  box.centerY = (ground.south + ground.north) / 2
  box.sizeX = size(ground.east - ground.west)
  box.sizeY = size(ground.north - ground.south)
  box.bottom = ground.lowest - kCloudSeaGroundMargin
  box.cover = sea.cover
  box.feather = kCloudSeaFeather
  if not (sea.top > box.bottom) then
    return nil, "WARVK_CLOUD_SEA_BELOW_GROUND", "云海顶高 " .. meters(sea.top) .. " 不高于盒底 " .. meters(box.bottom)
      .. "（地图最低地面 " .. meters(ground.lowest) .. " 以下 100）；请调高顶高。"
  end
  box.sizeZ = sea.top - box.bottom
  local horizontal = box.sizeY < box.sizeX and box.sizeY or box.sizeX
  if box.sizeZ > horizontal then
    return nil, "WARVK_CLOUD_SEA_TOO_TALL", "云海盒高 " .. meters(box.sizeZ) .. " 超过水平全尺寸较小者 " .. meters(horizontal)
      .. "；顶高最多 " .. meters(box.bottom + horizontal) .. "。"
  end
  box.centerZ = (sea.top + box.bottom) / 2
  local function inRange(v) return v >= -kCoordinateMax and v <= kCoordinateMax end
  if not inRange(box.centerX) or not inRange(box.centerY) or not inRange(box.centerZ) then
    return nil, "WARVK_CLOUD_SEA_RANGE", "云海盒中心超出 WarVK 坐标范围（绝对值 1000000）。"
  end
  return box
end

function M.cloudSeaQuery(box)
  return "warvk:v1;localFog.createBox;r:" .. meters(box.centerX) .. ";r:" .. meters(box.centerY) .. ";r:" .. meters(box.centerZ)
    .. ";r:" .. meters(box.sizeX) .. ";r:" .. meters(box.sizeY) .. ";r:" .. meters(box.sizeZ) .. ";r:" .. meters(box.cover)
    .. ";r:" .. meters(box.feather)
end

-- 设置互相覆盖时的提醒（WarVKSettingsWarnings）。
function M.warnings(s)
  local out = {}
  if s.sunDirection and s.celestialMotion == true then
    out[#out + 1] = { code = "WARVK_SUN_DIRECTION_OVERRIDDEN",
      message = "天体运行为开：日夜循环每帧覆盖太阳方向，设的方向在游戏里看不出效果。要固定方向，把天体运行设为关或不设置。" }
  end
  if s.sunColor and s.timeColorGrading == true then
    out[#out + 1] = { code = "WARVK_SUN_COLOR_OVERRIDDEN",
      message = "按时间调色为开：日夜循环每帧覆盖太阳颜色，设的颜色在游戏里看不出效果。要固定颜色，把按时间调色设为关或不设置"
        .. "（关会同时关闭整个昼夜系统）。" }
  end
  return out
end

-- 联动、map_warvk_get 和世界页预览用的命令集：全局设置命令、每盏灯的命令（按编辑器 id）、点光阴影设置（灯 id 前后两半）、
-- 实际写出的两个昼夜开关、设置互相覆盖的提醒；给了地图地面时另算云海盒（或它的问题）。
-- 编辑器只比较这些文字决定发什么，自己不拼命令。
function M.commandSet(s, ground)
  local lights = {}
  for _, light in ipairs(s.pointLights) do
    lights[#lights + 1] = { id = light.id, create = M.lightCreate(light), position = M.lightPosition(light),
      color = M.lightColor(light), radius = M.lightRadius(light), destroy = M.lightDestroy(light.id),
      castsShadow = light.castsShadow, shadow = M.lightShadow(light.castsShadow) }
  end
  local result = { settings = M.settingCommands(s), lights = lights, warnings = M.warnings(s),
    pointShadow = s.pointShadow and M.shadowConfig(s.pointShadow) or nil,
    effective = { celestialMotion = effective(s.celestialMotion, s.sunDirection),
      timeColorGrading = effective(s.timeColorGrading, s.sunColor) } }
  if s.cloudSea and ground then
    local box, code, message = M.cloudSeaBox(s.cloudSea, ground)
    if box then
      result.cloudSea = { query = M.cloudSeaQuery(box), centerX = box.centerX, centerY = box.centerY, centerZ = box.centerZ,
        sizeX = box.sizeX, sizeY = box.sizeY, sizeZ = box.sizeZ, bottom = box.bottom, feather = box.feather }
    else
      result.cloudSeaProblem = { code = code, message = message }
    end
  end
  return result
end

return M
