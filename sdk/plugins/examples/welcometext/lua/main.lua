-- 开场文字：示范脚本段（往地图脚本里写代码）和保存检查。
-- 这两个函数在保存时运行，每次都是新建的 Lua 状态：不要指望上一次留下的变量，也不要按 pairs 的顺序写东西。

local MAX_BYTES = 1000 -- 1.27a 的字符串常量太长会编译不过，留出余地

local function showSection(input)
  local settings = input.settings
  if not settings.text or settings.text == "" then return nil end -- 没填文字：这张图什么都不写
  local text = audastra.format.jassString(settings.text)
  return {
    anchors = {
      functions = {
        "function welcometext_Show takes nothing returns nothing",
        "    call DisplayTimedTextToForce(GetPlayersAll(), " .. audastra.format.fixed(settings.seconds, 2) .. ", " .. text .. ")",
        "    call DestroyTimer(GetExpiredTimer())",
        "endfunction",
      },
      main_end = {
        "call TimerStart(CreateTimer(), " .. audastra.format.fixed(settings.delay, 2) .. ", false, function welcometext_Show)",
      },
    },
  }
end

local function checkText()
  local bytes = audastra.save.read("audastra\\welcometext\\settings.json")
  if not bytes then return nil end
  if #bytes > MAX_BYTES then
    return {
      { severity = "error", code = "WELCOMETEXT_TOO_LONG", member = "audastra\\welcometext\\settings.json",
        message = "开场文字太长（" .. #bytes .. " 字节），游戏编译不过，请改短到 " .. MAX_BYTES .. " 字节以内。" },
    }
  end
  return nil
end

return { showSection = showSection, checkText = checkText }
