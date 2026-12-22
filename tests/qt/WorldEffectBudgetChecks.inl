// 播放中的特效数量控制：借用本测试文件的提交后端，只验证取样和增减，不代表真实显卡速度。
void WorldViewportTests::EffectBudgetFollowsCompletedFramesWhilePlaying() {
    // 播放中特效数量按画完帧的耗时增减。视口的画面修订（19）和地图编辑修订（99）是两套编号，
    // 这里故意不同：两者相同的夹具看不出“样本全被跳过”。
    using namespace War3Map::Render;
    static std::uint64_t frameCostNs; // 夹具里每帧的绘制耗时
    BackendState state; active = &state; frameCostNs = 1'000'000;
    auto api = PreviewBackend(true);
    EditorPresentationFixture<BackendState>::Enable(api, state.editor);
    api.getFrameMetrics = [](War3RendererHandle h, std::uint64_t after, War3RenderFrameMetricsV2* records,
        std::uint32_t capacity, War3RenderFrameMetricsPageV2* page) -> std::int32_t {
        const auto code = EditorPresentationFixture<BackendState>::Metrics(h, after, records, capacity, page);
        for (std::uint32_t i = 0; !code && i < page->count; ++i) {
            auto& record = records[i]; auto& particles = record.completed.particles;
            record.flags |= WAR3_RENDER_FRAME_METRICS_WINDOW_ATTACHED;
            record.completedSteadyNs = record.completed.view.frameCount * 66'000'000ull;
            record.drawCpuNs = frameCostNs;
            particles = static_cast<BackendState*>(h)->particles;
            particles.sceneVersion = record.completed.skin.sceneVersion;
            particles.contentVersion = record.completed.skin.contentVersion;
        }
        return code;
    };
    WorldViewport viewport(nullptr, &api);
    viewport.resize(320, 240); QVERIFY(Bind(viewport, 19));
    viewport.show(); QApplication::processEvents();
    QCOMPARE(viewport.DocumentRevision(), std::uint64_t{19});

    constexpr std::size_t count = 300; // 省电档起始上限 256，先省略 44 个
    const auto model = AnimationParticleContinuityTest::Model(), texture = AnimationParticleContinuityTest::Texture();
    std::vector<AnimationInstanceSpec> specs(count);
    for (std::size_t i = 0; i < count; ++i) {
        auto& spec = specs[i]; spec.identity = {i + 1, 8}; spec.hostKey = "budget:" + std::to_string(i);
        spec.model.modelPath = "continuity.mdx"; spec.sequenceIndex = 0; spec.elapsedMs = 500 + 37 * i; spec.playing = true;
        spec.model.position = {static_cast<float>(i % 20) * 4 - 40, static_cast<float>(i / 20) * 4 - 30, 0};
    }
    AnimationLimits limits; limits.enableParticles = true; limits.retainUnsupportedStatic = true;
    limits.playbackPolicy = AnimationPlaybackPolicy::InteractivePreview;
    auto service = ModelAnimationService::Create({8, 99, "effect-budget"}, specs,
        [&](std::string_view path, std::uint64_t) {
            return Result<AnimationResource>::Success({path == "continuity.mdx" ? model : texture,
                "effect-budget-fixture", std::string(64, 'd')});
        }, limits);
    QVERIFY2(service.Succeeded(), service.diagnostics.empty() ? "no diagnostics" : service.diagnostics.front().code.c_str());
    WorldAnimationPlayer player(viewport);
    player.SetEffectQuality(AnimationPreviewQuality::PowerSaving);
    AnimationAdvance initial; initial.worldView = viewport.AnimationViewSnapshot();
    initial.worldCamera = AnimationWorldCamera(initial.worldView->camera);
    initial.previewParticleBudget = AnimationParticleFrameBudget{256, 256 * 9};
    auto first = (*service.value)->Prepare(nullptr, initial); QVERIFY(first.Succeeded());
    QCOMPARE((*first.value)->budgetParticleInstances, count - 256);
    QVERIFY((*first.value)->documentRevision != viewport.DocumentRevision());
    const bool installed = player.Install(*service.value, *first.value, {}, [] { return true; });
    const auto& failure = viewport.LastAnimationFailure();
    QVERIFY2(installed, failure.diagnostics.empty() ? "no diagnostics"
        : (failure.diagnostics.front().code + " " + failure.diagnostics.front().message).c_str());
    QVERIFY(player.Playing());
    // 每接收一帧就画完一帧，直到条件成立或超时。
    const auto play = [&](const auto& done) {
        QElapsedTimer clock; clock.start(); std::uint64_t drawn = 0;
        while (!done() && clock.elapsed() < 15000) {
            if (player.Frame() && player.Frame()->contentVersion != drawn) { drawn = player.Frame()->contentVersion; Frame(&state); }
            QTest::qWait(2);
        }
        return done();
    };
    // 耗时低：样本进入控制器，上限升高，并且后面的帧真的多播，不再省略。
    QVERIFY(play([&] { return player.EffectBudgetStatus().hasCompletedFrameSample; }));
    QVERIFY(play([&] { return player.EffectBudgetStatus().instanceLimit > 256; }));
    QVERIFY(play([&] { return player.Frame()->budgetParticleInstances == 0; }));
    // 耗时高：上限降低，又开始省略。
    const auto raised = player.EffectBudgetStatus().instanceLimit; frameCostNs = 60'000'000;
    QVERIFY(play([&] { return player.EffectBudgetStatus().instanceLimit < raised; }));
    QVERIFY(play([&] { return player.Frame()->budgetParticleInstances > 0; }));
    player.SetPlaying(false);
}
