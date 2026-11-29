// WarVK 光照核心在 MSVC 下的冒烟检查：中午的世界光、编辑器右手相机下的四级级联、接收端 UBO 大小。
// 跨编译器 sin/pow 可能差几个 ULP，这里不做与 WarVK 逐位相同的比较（那由 WarVK 一侧的一致性测试负责）。

#include "wlc_csm.h"
#include "wlc_receiver.h"
#include "wlc_sun.h"

#include <DirectXMath.h>

#include <cmath>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {

void Require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

bool Finite(const war3_lighting::Mat4& matrix) {
    for (const auto& row : matrix.row)
        for (std::size_t i = 0; i < 4; ++i)
            if (!std::isfinite(row[i])) return false;
    return true;
}

war3_lighting::Mat4 ToMat4(DirectX::FXMMATRIX matrix) {
    DirectX::XMFLOAT4X4 stored;
    DirectX::XMStoreFloat4x4(&stored, matrix);
    war3_lighting::Mat4 result;
    static_assert(sizeof(stored) == sizeof(result));
    std::memcpy(&result, &stored, sizeof(result));
    return result;
}

void NoonLight() {
    const war3_lighting::LightingSettings settings;
    const auto frame = war3_lighting::ResolveFrameLight(settings, 0.5f, false);
    Require(frame.world.sunMode == 2, "noon replaces light 0 with the sun");
    Require(frame.world.sunDirection[2] < 0, "the noon sun shines downward");
    for (const float channel : frame.world.sunColor) Require(std::isfinite(channel) && channel >= 0, "sun colour finite");
    Require(frame.sun.day, "noon is day");
    war3_lighting::LightingSettings off;
    off.sun.enabled = false;
    Require(war3_lighting::ResolveFrameLight(off, 0.5f, false).world.sunMode == 1, "a disabled sun keeps only its ambient");
    std::cout << "noon: sunMode 2, direction (" << frame.world.sunDirection[0] << ", " << frame.world.sunDirection[1] << ", "
              << frame.world.sunDirection[2] << ")\n";
}

void EditorCascades() {
    using namespace DirectX;
    // 编辑器右手相机：目标原点、距离 1650、俯角 56°，游戏投影（竖直视场 0.4902613×70°、16:9、近 100、远 5000）。
    const float pitch = XMConvertToRadians(56.0f), yaw = XMConvertToRadians(-90.0f);
    const auto target = XMVectorSet(0, 0, 0, 1);
    const auto eye = XMVectorSet(1650 * std::cos(pitch) * std::cos(yaw), 1650 * std::cos(pitch) * std::sin(yaw),
        1650 * std::sin(pitch), 1);
    const auto view = XMMatrixLookAtRH(eye, target, XMVectorSet(0, 0, 1, 0));
    const auto proj = XMMatrixPerspectiveFovRH(XMConvertToRadians(0.4902613f * 70.0f), 16.0f / 9.0f, 100.0f, 5000.0f);
    war3_lighting::CsmCamera camera;
    camera.valid = true;
    camera.view = ToMat4(view);
    camera.proj = ToMat4(proj);
    camera.invView = ToMat4(XMMatrixInverse(nullptr, view));
    camera.invProj = ToMat4(XMMatrixInverse(nullptr, proj));
    camera.frameSerial = 1;
    float nearZ = 0, farZ = 0;
    Require(war3_lighting::CsmCalculator::ExtractPerspectiveNearFar(camera.proj, nearZ, farZ)
        && std::abs(nearZ - 100) < 0.01f && std::abs(farZ - 5000) < 1, "near and far read back from the RH projection");
    const auto sun = war3_lighting::ResolveFrameLight(war3_lighting::LightingSettings{}, 0.5f, false).sun;
    war3_lighting::CsmCalculator calculator;
    calculator.SetGroundHint(0, camera.frameSerial);
    const war3_lighting::CsmConfig config;
    const auto data = calculator.Compute(camera, sun.direction, config);
    Require(data.cascadeCount == 4, "four cascades");
    float previous = 0;
    for (std::uint32_t i = 0; i < data.cascadeCount; ++i) {
        const auto& cascade = data.cascades[i];
        Require(Finite(cascade.lightViewProj), "cascade matrix finite");
        Require(cascade.splitFar > previous && cascade.splitFar <= config.maxDistance + 1, "cascade splits increase");
        Require(std::isfinite(cascade.texelSize) && cascade.texelSize > 0, "cascade texel size positive");
        previous = cascade.splitFar;
    }
    // 首帧建立光空间基与斜投影平面；之后静止的相机每帧给出相同的级联。
    camera.frameSerial = 2; calculator.SetGroundHint(0, camera.frameSerial);
    const auto second = calculator.Compute(camera, sun.direction, config);
    camera.frameSerial = 3; calculator.SetGroundHint(0, camera.frameSerial);
    const auto third = calculator.Compute(camera, sun.direction, config);
    Require(third.cascadeCount == 4 && std::memcmp(&third.cascades, &second.cascades, sizeof(second.cascades)) == 0,
        "a still camera keeps the same cascades");
    std::cout << "cascades: 4, splits " << data.cascades[0].splitFar << " / " << data.cascades[1].splitFar << " / "
              << data.cascades[2].splitFar << " / " << data.cascades[3].splitFar << '\n';
}

void ReceiverSize() {
    static_assert(sizeof(war3_lighting::ReceiverUniform) == 768u);
    Require(sizeof(war3_lighting::ReceiverUniform) == 768u, "receiver UBO is 768 bytes");
}

} // namespace

int main() {
    try {
        NoonLight();
        EditorCascades();
        ReceiverSize();
        std::cout << "WarVK lighting core: noon light, editor cascades and receiver size passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
