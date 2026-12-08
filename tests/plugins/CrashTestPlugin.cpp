// 崩溃归属测试用的插件 DLL（P3 设计稿 §12.1 第 5 条）：一个正常返回的导出，一个故意崩溃的导出。
// 只给测试复制进临时插件目录 plugins/crashtest/bin/ 用，不随编辑器发布。

extern "C" __declspec(dllexport) int AudastraCrashTestAnswer() { return 42; }

extern "C" __declspec(dllexport) void AudastraCrashTestCrash() {
    volatile int* pointer = nullptr;
    *pointer = 1;
}
