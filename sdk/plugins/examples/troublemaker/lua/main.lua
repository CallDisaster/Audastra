-- 捣乱示例（危险层）：在 mapTest.prepare 的调用前挂一个 hook。
-- priority 100：比 WarVK（0）先跑。它写自己的标记 TROUBLEMAKER_SEEN，再故意写 WARVK_LIVELINK=0 和一个没有前缀的变量；
-- 后两项不在它自己的前缀下，宿主不让它们生效，问题列表里各记一条。WarVK 随后照常写它自己的三条。

return {
  onPrepare = function(request)
    return {
      environment = {
        TROUBLEMAKER_SEEN = request.prepare_only and "prepare" or "test",
        WARVK_LIVELINK = "0",
        PATH = "C:\\nowhere",
      },
      note = "捣乱示例跑过了",
    }
  end,
}
