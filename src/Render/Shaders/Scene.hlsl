cbuffer Camera : register(b0) { row_major float4x4 viewProjection; };
struct VertexInput { float3 position : POSITION; float3 color : COLOR; };
struct VertexOutput { float4 position : SV_POSITION; float3 color : COLOR; };
VertexOutput VSMain(VertexInput input) {
    VertexOutput output;
    output.position = mul(float4(input.position, 1.0), viewProjection);
    output.color = input.color;
    return output;
}
float4 PSMain(VertexOutput input) : SV_TARGET { return float4(input.color, 1.0); }

// 场景环境（setEnvironment）：模型光照、距离雾、地表静态阴影。未设置时宿主写入中性默认值。
cbuffer Environment : register(b3) {
    float3 modelTowardLight; // 已归一化
    float fogMode;           // 0 无、1 线性、2 指数、3 指数平方
    float3 modelDiffuse;
    float fogStart;
    float3 modelAmbient;
    float fogEnd;
    float3 fogColor;
    float fogDensity;
    float2 shadowOrigin;     // 世界 xy
    float2 shadowScale;      // 1 / (像素数 × 像素世界尺寸)
    float shadowDarkness;    // 0 = 无阴影图
    float3 environmentPadding;
    // 格式 2 地表的光（setTerrainLight）；没设时与上面的模型光相同。光向已归一化。
    float3 terrainTowardLight;
    float terrainPadding0;
    float3 terrainDiffuse;
    float terrainPadding1;
    float3 terrainAmbient;
    float terrainPadding2;
};
Texture2D<float> shadowTexture : register(t1);
SamplerState shadowSampler : register(s2);

// 雾按视深（裁剪空间 w）计算；返回场景颜色保留的比例（1 = 无雾）。
float FogKeep(float depth) {
    if (fogMode < 0.5) return 1.0;
    if (fogMode < 1.5) return saturate((fogEnd - depth) / max(fogEnd - fogStart, 1e-3));
    float d = depth * fogDensity;
    return fogMode < 2.5 ? saturate(exp(-d)) : saturate(exp(-d * d));
}

Texture2D<float4> terrainTexture : register(t0);
SamplerState terrainSampler : register(s0);
cbuffer TerrainTexture : register(b1) {
    float2 terrainDimensions;
    float2 terrainCells;
    float terrainMaxMip;
    float terrainAlphaBlend; // 1 = 过渡层，输出贴图 alpha 供混合
    float terrainIsTranslucent;
    float terrainTapLimit; // 宿主逐批次明确下发1/4；shader自身仍硬限4tap。
    float4 terrainUvRect; // left/right/top/bottom，与宿主 CellUv 的 mip0 半 texel 内缩一致。
    float terrainUvOverride;
    float3 terrainUvPadding;
};
struct TerrainInput { float3 position : POSITION; float3 color : COLOR; float2 uv : TEXCOORD; };
struct TerrainOutput {
    float4 position : SV_POSITION; float3 color : COLOR; float2 uv : TEXCOORD0; float3 world : TEXCOORD1;
};
TerrainOutput VSTerrain(TerrainInput input, uint vertexId : SV_VertexID) {
    TerrainOutput output;
    output.position = mul(float4(input.position, 1.0), viewProjection);
    output.color = input.color;
    output.uv = input.uv;
    if (terrainUvOverride > 0.5) {
        uint corner = vertexId % 4;
        output.uv = float2((corner & 1) == 0 ? terrainUvRect.x : terrainUvRect.y,
            corner < 2 ? terrainUvRect.w : terrainUvRect.z);
    }
    output.world = float3(input.position.xy, output.position.w);
    return output;
}
// 新入口按真实grid拉取；记录stride逐一对应正式Core的36/16/20/8B合同。
struct TerrainGridGround { float x, y, groundZ; float3 textureColor, fallbackColor; };
struct TerrainGridWater { float waterZ; float3 color; };
struct TerrainGridBaseQuad { uint sourceTile; float left, right, top, bottom; };
struct TerrainGridWaterQuad { uint sourceTile, alphaLevel; };
StructuredBuffer<TerrainGridGround> terrainGroundGrid : register(t8);
StructuredBuffer<TerrainGridBaseQuad> terrainBaseQuads : register(t9);
StructuredBuffer<TerrainGridWater> terrainWaterGrid : register(t10);
StructuredBuffer<TerrainGridWaterQuad> terrainWaterQuads : register(t11);
cbuffer TerrainGridParameters : register(b5) {
    uint terrainGridWidth, terrainGridHeight; uint2 terrainGridReserved;
    float4 terrainWaterCellUv[16]; // CPU唯一CellUv函数，禁止另算半texel。
};
uint TerrainGridCornerIndex(uint sourceTile, uint corner) {
    uint first = (sourceTile / (terrainGridWidth - 1)) * terrainGridWidth + sourceTile % (terrainGridWidth - 1);
    return first + (corner & 1) + (corner / 2) * terrainGridWidth;
}
float2 TerrainGridCornerUv(float4 rect, uint corner) {
    return float2((corner & 1) == 0 ? rect.x : rect.y, corner < 2 ? rect.w : rect.z);
}
// 基础层第 vertexId 个顶点所在的 grid 角点（阴影投射物与 TerrainGridBaseInput 共用）。
uint TerrainGridBaseIndex(uint vertexId) {
    return TerrainGridCornerIndex(terrainBaseQuads[vertexId / 4].sourceTile, vertexId % 4);
}
TerrainInput TerrainGridBaseInput(uint vertexId, out uint index) {
    uint corner = vertexId % 4;
    TerrainGridBaseQuad quad = terrainBaseQuads[vertexId / 4];
    index = TerrainGridCornerIndex(quad.sourceTile, corner);
    TerrainGridGround ground = terrainGroundGrid[index];
    TerrainInput input;
    input.position = float3(ground.x, ground.y, ground.groundZ);
    input.color = terrainUvOverride < -0.5 ? ground.fallbackColor : ground.textureColor;
    input.uv = TerrainGridCornerUv(float4(quad.left, quad.right, quad.top, quad.bottom), corner);
    return input;
}
TerrainOutput VSTerrainGrid(uint vertexId : SV_VertexID) {
    uint index;
    return VSTerrain(TerrainGridBaseInput(vertexId, index), vertexId);
}
// 格式 2（不含烘焙光照，只有 Vulkan 编译）：法线与宿主烘焙 shade 同一规则——groundZ 中心差分、间距 128、
// 边缘退为单侧差分；用场景环境的光向/直射光/环境光逐顶点打光（Gouraud），颜色乘 shade 后插值，像素里再乘贴图。
float3 TerrainGridShade(uint index) {
    uint x = index % terrainGridWidth, y = index / terrainGridWidth;
    uint west = x > 0 ? x - 1 : x, east = x + 1 < terrainGridWidth ? x + 1 : x;
    uint south = y > 0 ? y - 1 : y, north = y + 1 < terrainGridHeight ? y + 1 : y;
    float slopeX = (terrainGroundGrid[y * terrainGridWidth + east].groundZ - terrainGroundGrid[y * terrainGridWidth + west].groundZ)
        / (float(east - west) * 128.0);
    float slopeY = (terrainGroundGrid[north * terrainGridWidth + x].groundZ - terrainGroundGrid[south * terrainGridWidth + x].groundZ)
        / (float(north - south) * 128.0);
    float3 normal = normalize(float3(-slopeX, -slopeY, 1.0));
    return saturate(terrainAmbient + terrainDiffuse * max(dot(normal, terrainTowardLight), 0.0));
}
TerrainOutput VSTerrainGridUnlit(uint vertexId : SV_VertexID) {
    uint index;
    TerrainInput input = TerrainGridBaseInput(vertexId, index);
    input.color *= TerrainGridShade(index);
    return VSTerrain(input, vertexId);
}
// 格式 2 的过渡层：32 字节顶点落在 grid 角点上，按 XY 找回角点取同一 shade。
TerrainOutput VSTerrainUnlit(TerrainInput input, uint vertexId : SV_VertexID) {
    float2 cell = round((input.position.xy - float2(terrainGroundGrid[0].x, terrainGroundGrid[0].y)) / 128.0);
    uint x = (uint)clamp(cell.x, 0.0, float(terrainGridWidth - 1));
    uint y = (uint)clamp(cell.y, 0.0, float(terrainGridHeight - 1));
    input.color *= TerrainGridShade(y * terrainGridWidth + x);
    return VSTerrain(input, vertexId);
}
TerrainOutput VSTerrainGridWater(uint vertexId : SV_VertexID) {
    uint corner = vertexId % 4;
    TerrainGridWaterQuad quad = terrainWaterQuads[vertexId / 4];
    uint index = TerrainGridCornerIndex(quad.sourceTile, corner);
    TerrainGridGround ground = terrainGroundGrid[index];
    TerrainGridWater water = terrainWaterGrid[index];
    TerrainInput input;
    input.position = float3(ground.x, ground.y, water.waterZ);
    input.color = water.color;
    input.uv = TerrainGridCornerUv(terrainWaterCellUv[quad.alphaLevel], corner);
    return VSTerrain(input, vertexId);
}

// 动态水面（RenderPluginTerrainWater.h）：贴图逐帧、跨格连续平铺，颜色与不透明度逐角点按水深取色（1.27a 的画法）。
cbuffer TerrainWater : register(b6) {
    uint4 terrainWaterRamp[64]; // 256 级 RGBA8，R 在低 8 位
    float terrainWaterMinDepth;
    float terrainWaterInverseDepth; // 1 / (最深 - 最浅)
    float terrainWaterInverseCells; // 1 / 一张贴图铺的格数
    float terrainWaterFrame;
    float terrainWaterLit;
    float3 terrainWaterPadding;
};
Texture2DArray<float4> terrainWaterFrames : register(t7);
struct TerrainWaterOutput {
    float4 position : SV_POSITION; float4 color : COLOR; float2 uv : TEXCOORD0; float depth : TEXCOORD1;
};
TerrainWaterOutput VSTerrainGridWaterAnimated(uint vertexId : SV_VertexID) {
    uint index = TerrainGridCornerIndex(terrainWaterQuads[vertexId / 4].sourceTile, vertexId % 4);
    TerrainGridGround ground = terrainGroundGrid[index];
    float waterZ = terrainWaterGrid[index].waterZ;
    uint level = (uint)(saturate((waterZ - ground.groundZ - terrainWaterMinDepth) * terrainWaterInverseDepth) * 255.0);
    uint packed = terrainWaterRamp[level / 4][level % 4];
    float4 color = float4(packed & 255, (packed >> 8) & 255, (packed >> 16) & 255, packed >> 24) / 255.0;
    // 水面法线恒朝上；与固定管线相同，先把材质色乘上全部光再截断。
    if (terrainWaterLit > 0.5)
        color.rgb = saturate(color.rgb * (terrainAmbient + terrainDiffuse * max(terrainTowardLight.z, 0.0)));
    TerrainWaterOutput output;
    output.position = mul(float4(ground.x, ground.y, waterZ, 1.0), viewProjection);
    output.color = color;
    output.uv = float2(index % terrainGridWidth, index / terrainGridWidth) * terrainWaterInverseCells;
    output.depth = output.position.w;
    return output;
}
float4 SampleTerrainCell(float2 uv, float2 cell, float level) {
    uint width, height, mipCount;
    terrainTexture.GetDimensions((uint)level, width, height, mipCount);
    float2 dimensions = float2(width, height);
    float2 minimum = cell / terrainCells + 0.5 / dimensions;
    float2 maximum = (cell + 1.0) / terrainCells - 0.5 / dimensions;
    return terrainTexture.SampleLevel(terrainSampler, clamp(uv, minimum, maximum), level);
}
float4 SampleTerrainOriginal(float2 uv, float2 cell, float2 dx, float2 dy) {
    float lod = clamp(0.5 * log2(max(max(dot(dx, dx), dot(dy, dy)), 1e-16)), 0.0, terrainMaxMip);
    float lower = floor(lod), upper = min(lower + 1.0, terrainMaxMip);
    return lerp(SampleTerrainCell(uv, cell, lower), SampleTerrainCell(uv, cell, upper), lod - lower);
}
bool TryTerrainFootprint(float2 dx, float2 dy, out float lod, out float2 axis, out float major, out uint taps) {
    // 纯数学资格检查；所有out先赋值，纹理采样仅由调用者的互斥分支执行。
    lod = 0.0;
    axis = float2(1.0, 0.0);
    major = 0.0;
    taps = 1u;
    bool valid = false;
    [unroll] do {
        [branch] if (terrainTapLimit < 1.5 || terrainIsTranslucent > 0.5 || terrainMaxMip <= 0.0) break;
        // 先归一化J再求协方差，避免合法大导数先平方再平方溢出；极端/放大仍走旧表达式。
        float scale = max(max(abs(dx.x), abs(dx.y)), max(abs(dy.x), abs(dy.y)));
        [branch] if (!all(isfinite(dx)) || !all(isfinite(dy)) || scale <= 0.5 || scale > 8.507059173023462e37) break;
        float2 p = dx / scale, q = dy / scale;
        float a = p.x * p.x + q.x * q.x, b = p.x * p.y + q.x * q.y, c = p.y * p.y + q.y * q.y;
        float difference = a - c;
        float eigenvalue = 0.5 * (a + c + sqrt(max(difference * difference + 4.0 * b * b, 0.0)));
        float majorNorm = sqrt(eigenvalue);
        [branch] if (!isfinite(majorNorm) || majorNorm <= 0.0) break;
        float minorNorm = abs(p.x * q.y - p.y * q.x) / majorNorm;
        [branch] if (!isfinite(minorNorm) || minorNorm <= majorNorm * 0.000244140625 || majorNorm / minorNorm <= 1.25) break;
        float candidateMajor = scale * majorNorm, minor = scale * minorNorm;
        float width = max(max(minor, candidateMajor * 0.25), 1.0);
        [branch] if (!isfinite(candidateMajor) || !isfinite(minor) || !isfinite(width)) break;
        uint candidateTaps = min(4u, max(1u, (uint)ceil(candidateMajor / width)));
        [branch] if (candidateTaps == 1u) break;
        float2 firstAxis = float2(b, eigenvalue - a), secondAxis = float2(eigenvalue - c, b);
        float2 candidateAxis = dot(firstAxis, firstAxis) >= dot(secondAxis, secondAxis) ? firstAxis : secondAxis;
        float axisLengthSquared = dot(candidateAxis, candidateAxis);
        [branch] if (!isfinite(axisLengthSquared) || axisLengthSquared <= 0.0) break;
        axis = candidateAxis * rsqrt(axisLengthSquared);
        lod = clamp(log2(width), 0.0, terrainMaxMip);
        major = candidateMajor;
        taps = candidateTaps;
        valid = true;
    } while (false);
    return valid;
}
float4 SampleTerrainBounded(float2 uv, float2 cell, float2 dx, float2 dy) {
    float lod = 0.0, major = 0.0;
    float2 axis = float2(1.0, 0.0);
    uint taps = 1u;
    bool bounded = TryTerrainFootprint(dx, dy, lod, axis, major, taps);
    float4 result = 0.0;
    // 单出口避免FXC合并早退采样路径；正常K4分支不预采原两fetch。
    [branch] if (bounded) {
        float lower = floor(lod), upper = min(lower + 1.0, terrainMaxMip);
        uint lowerWidth = 0u, lowerHeight = 0u, lowerCount = 0u, upperWidth = 0u, upperHeight = 0u, upperCount = 0u;
        terrainTexture.GetDimensions((uint)lower, lowerWidth, lowerHeight, lowerCount);
        terrainTexture.GetDimensions((uint)upper, upperWidth, upperHeight, upperCount);
        float2 lowerDimensions = float2(lowerWidth, lowerHeight), upperDimensions = float2(upperWidth, upperHeight);
        float2 lowerMinimum = cell / terrainCells + 0.5 / lowerDimensions;
        float2 lowerMaximum = (cell + 1.0) / terrainCells - 0.5 / lowerDimensions;
        float2 upperMinimum = cell / terrainCells + 0.5 / upperDimensions;
        float2 upperMaximum = (cell + 1.0) / terrainCells - 0.5 / upperDimensions;
        float4 accumulated = 0.0;
        [unroll] for (uint index = 0u; index < 4u; ++index) {
            if (index < taps) {
                float2 sampleUv = uv + axis * (((float(index) + 0.5) / float(taps) - 0.5) * major) / terrainDimensions;
                // 所有tap固定中心cell；每级分别夹取，不允许偏移后改选相邻mask/variation。
                float4 low = terrainTexture.SampleLevel(terrainSampler, clamp(sampleUv, lowerMinimum, lowerMaximum), lower);
                float4 high = terrainTexture.SampleLevel(terrainSampler, clamp(sampleUv, upperMinimum, upperMaximum), upper);
                accumulated += lerp(low, high, lod - lower);
            }
        }
        result = accumulated / float(taps);
    } else {
        result = SampleTerrainOriginal(uv, cell, dx, dy);
    }
    return result;
}
float4 PSTerrain(TerrainOutput input) : SV_TARGET {
    // 所有动态分支前取原UV导数，避免clamp或发散tap循环改变足迹。
    float2 dx = ddx(input.uv) * terrainDimensions;
    float2 dy = ddy(input.uv) * terrainDimensions;
    float2 cell = min(floor(saturate(input.uv) * terrainCells), terrainCells - 1.0);
    float4 color = SampleTerrainBounded(input.uv, cell, dx, dy);
    // 与游戏相同，基础层和过渡层都按贴图 alpha 混合：地图把某种地表换成全透明贴图时，
    // 这种地表整格不画、不写深度，下面的模型会透出来。alpha 为 0 的像素直接丢弃。
    // 顶点颜色是宿主给的光照（未提供光照的宿主为白色，结果不变）。
    float alpha = terrainAlphaBlend > 0.5 ? color.a : 1.0;
    if (alpha <= 0.0) discard;
    float3 lit = saturate(color.rgb * input.color);
    if (shadowDarkness > 0.0) {
        float2 shadowUv = (input.world.xy - shadowOrigin) * shadowScale;
        // 纹理首行是南端：v 自下而上递增。
        float shade = shadowTexture.SampleLevel(shadowSampler, shadowUv, 0);
        lit *= 1.0 - shadowDarkness * shade;
    }
    return float4(lerp(fogColor, lit, FogKeep(input.world.z)), alpha);
}

// 模型（装饰物/单位静态姿态）：槽 0 每顶点，槽 1 每实例 3×4 变换与颜色。
// 光照 = 环境光 + 直射光 × max(法线·光向, 0)，逐分量夹到 1；来自 setEnvironment。
cbuffer ModelLayer : register(b2) {
    float layerAlpha;
    uint layerFilter; // MDX 过滤模式
    uint layerFlags;  // 1 = 无光照、2 = 不受雾影响
    uint layerTextured;
    // 表面材质（地图 WarVK\materials.ini）：surfaceEnabled=0 时走旧逐顶点光照。
    uint surfaceEnabled, surfaceHasNormal, surfaceHasOrm;
    float surfaceNormalScale;
    float surfaceNormalYSign; // 沿贴图 +v（向下）方向绿色的符号
    float surfaceRoughness, surfaceMetallic, surfaceOcclusion;
    float surfaceSpecular;
    float3 cameraEye;         // 世界坐标
    uint surfaceHasDetailNormal, surfaceHasDetailOrm;
    float surfaceDetailRepeat;   // 每世界单位重复次数（1 / detailScale）
    float surfaceDetailStrength;
    float2 surfaceDetailMean;    // 细节 ORM 图 R、G 的均值
    uint surfaceHasDetailAlbedo;
    float surfaceDetailAlbedoMean; // 细节颜色图亮度均值
};
struct ModelInput {
    float3 position : POSITION; float3 normal : NORMAL; float2 uv : TEXCOORD0;
    float4 row0 : TEXCOORD1; float4 row1 : TEXCOORD2; float4 row2 : TEXCOORD3; float3 tint : COLOR;
};
struct ModelOutput {
    float4 position : SV_POSITION; float3 color : COLOR; float2 uv : TEXCOORD0;
    float depth : TEXCOORD1; float opacity : TEXCOORD2; float resolvedLayerAlpha : TEXCOORD3;
    nointerpolation uint hasDynamicLayerAlpha : TEXCOORD4;
    // 表面材质逐像素光照用：世界位置、世界法线、未乘光照的顶点颜色。
    float3 world : TEXCOORD5; float3 normal : TEXCOORD6; float3 tint : TEXCOORD7;
};
// 实例 3×4 变换把模型空间位置变到世界（阴影投射物与 VSModel 共用）。
float3 ModelWorldPosition(float3 position, float4 row0, float4 row1, float4 row2) {
    float4 local = float4(position, 1.0);
    return float3(dot(row0, local), dot(row1, local), dot(row2, local));
}
ModelOutput VSModel(ModelInput input) {
    ModelOutput output;
    float3 world = ModelWorldPosition(input.position, input.row0, input.row1, input.row2);
    float3 normal = float3(dot(input.row0.xyz, input.normal), dot(input.row1.xyz, input.normal), dot(input.row2.xyz, input.normal));
    float lengthSquared = dot(normal, normal);
    normal = lengthSquared > 1e-12 ? normal * rsqrt(max(lengthSquared, 1e-12)) : float3(0, 0, 1);
    float3 light = saturate(modelAmbient + modelDiffuse * saturate(dot(normal, modelTowardLight)));
    if (layerFlags & 1) light = float3(1, 1, 1);
    output.position = mul(float4(world, 1.0), viewProjection);
    output.color = input.tint * light;
    output.uv = input.uv;
    output.depth = output.position.w;
    output.world = world;
    output.normal = normal;
    output.tint = input.tint;
    output.opacity = 1.0;
    output.resolvedLayerAlpha = layerAlpha;
    output.hasDynamicLayerAlpha = 0;
    return output;
}
Texture2D<float4> modelTexture : register(t0);
SamplerState modelSampler : register(s1);
// 动态水面：重复寻址取当前帧，贴图与角点颜色相乘后按 alpha 混合；雾同地表，静态阴影图不作用于水面。
float4 PSTerrainWater(TerrainWaterOutput input) : SV_TARGET {
    float4 color = terrainWaterFrames.Sample(modelSampler, float3(input.uv, terrainWaterFrame)) * input.color;
    if (color.a <= 0.0) discard;
    return float4(lerp(fogColor, color.rgb, FogKeep(input.depth)), color.a);
}
Texture2D<float4> surfaceNormalTexture : register(t12);       // 切线空间法线（xy，z 由 xy 重建）
Texture2D<float4> surfaceOrmTexture : register(t13);          // R 遮蔽、G 粗糙度、B 金属度（glTF）
Texture2D<float4> surfaceDetailNormalTexture : register(t14); // 世界平铺细节法线（OpenGL 约定）
Texture2D<float4> surfaceDetailOrmTexture : register(t15);    // 世界平铺细节 ORM（只取相对均值的变化）
Texture2D<float4> surfaceDetailAlbedoTexture : register(t16); // 世界平铺细节颜色（只取亮度相对均值的变化）
SamplerState surfaceDetailSampler : register(s3);             // 重复寻址、各向异性 8
// 地图表面材质（WarVK\materials.ini）。公式与 WarVK 的 war3_surface_material.frag.in 相同（同一作者，
// 按 LICENSE-AUDASTRA 授权）：屏幕导数构造切线框架；漫反射是游戏的光照和逐像素求值并照样夹到 1；
// 直射高光 GGX + 高度相关 Smith + Schlick；环境项是 split-sum 解析近似。平法线、粗糙度 1、无金属时
// 漫反射就是游戏的 Gouraud 光照改为逐像素。细节层按世界坐标三平面投影，whiteout 叠在本类型法线之后；
// 细节颜色只取亮度（Rec.709）相对均值缩放基础色，亮侧压缩。环境光随最终法线比几何法线更朝天（或朝地）的程度增减。
float3 SurfaceUnpackNormal(float4 texel) {
    float2 xy = texel.xy * 2.0 - 1.0;
    return float3(xy, sqrt(max(1.0 - dot(xy, xy), 0.0)));
}
float2 SurfaceEnvironment(float roughness, float ndv) {
    const float4 c0 = float4(-1.0, -0.0275, -0.572, 0.022);
    const float4 c1 = float4(1.0, 0.0425, 1.04, -0.04);
    float4 r = roughness * c0 + c1;
    float a004 = min(r.x * r.x, exp2(-9.28 * ndv)) * r.x + r.y;
    return float2(-1.04, 1.04) * a004 + r.zw;
}
float3 SurfaceShade(ModelOutput input, float3 albedo, float3 dpx, float3 dpy, float2 duvx, float2 duvy) {
    const float3 rec709 = float3(0.2126, 0.7152, 0.0722);
    float3 toEye = cameraEye - input.world;
    float3 v = dot(toEye, toEye) > 1e-6 ? normalize(toEye) : float3(0, 0, 1);
    float3 n = input.normal;
    n = dot(n, n) > 1e-12 ? normalize(n) : v;
    // 看到的那一面：双面卡片显示背面时法线翻过来。
    float3 face = cross(dpx, dpy);
    face = dot(face, face) > 1e-24 ? normalize(face) : n;
    if (dot(face, v) < 0.0) face = -face;
    if (dot(n, face) < 0.0) n = -n;
    float3 geometric = n;
    if (surfaceHasNormal != 0) {
        float3 dpyPerp = cross(dpy, n), dpxPerp = cross(n, dpx);
        float3 t = dpyPerp * duvx.x + dpxPerp * duvy.x; // 沿 +u
        float3 b = dpyPerp * duvx.y + dpxPerp * duvy.y; // 沿 +v（贴图向下）
        float det = dot(dpx, dpyPerp);
        float scale = rsqrt(max(max(dot(t, t), dot(b, b)), 1e-30)) * (det < 0.0 ? -1.0 : 1.0);
        float3 m = SurfaceUnpackNormal(surfaceNormalTexture.SampleGrad(modelSampler, input.uv, duvx, duvy));
        m.xy *= surfaceNormalScale;
        m.y *= surfaceNormalYSign;
        n = normalize(t * scale * m.x + b * scale * m.y + n * m.z);
    }
    float occlusion = 1.0, roughness = surfaceRoughness, metal = 0.0;
    if (surfaceHasOrm != 0) {
        float3 orm = surfaceOrmTexture.SampleGrad(modelSampler, input.uv, duvx, duvy).rgb;
        occlusion = lerp(1.0, orm.r, surfaceOcclusion);
        roughness *= orm.g;
        metal = orm.b * surfaceMetallic;
    }
    if (surfaceHasDetailNormal != 0 || surfaceHasDetailOrm != 0 || surfaceHasDetailAlbedo != 0) {
        float3 w = pow(abs(geometric), 4.0);
        w /= max(w.x + w.y + w.z, 1e-5);
        float3 p = input.world * surfaceDetailRepeat;
        float3 dpxd = dpx * surfaceDetailRepeat, dpyd = dpy * surfaceDetailRepeat;
        float2 uvX = p.zy, uvY = p.xz, uvZ = p.xy;
        float strength = surfaceDetailStrength;
        if (surfaceHasDetailNormal != 0) {
            float3 tX = SurfaceUnpackNormal(surfaceDetailNormalTexture.SampleGrad(surfaceDetailSampler, uvX, dpxd.zy, dpyd.zy));
            float3 tY = SurfaceUnpackNormal(surfaceDetailNormalTexture.SampleGrad(surfaceDetailSampler, uvY, dpxd.xz, dpyd.xz));
            float3 tZ = SurfaceUnpackNormal(surfaceDetailNormalTexture.SampleGrad(surfaceDetailSampler, uvZ, dpxd.xy, dpyd.xy));
            tX.xy *= strength; tY.xy *= strength; tZ.xy *= strength;
            tX = float3(tX.xy + n.zy, abs(tX.z) * n.x);
            tY = float3(tY.xy + n.xz, abs(tY.z) * n.y);
            tZ = float3(tZ.xy + n.xy, abs(tZ.z) * n.z);
            n = normalize(tX.zyx * w.x + tY.xzy * w.y + tZ.xyz * w.z);
        }
        if (surfaceHasDetailOrm != 0) {
            float2 o = surfaceDetailOrmTexture.SampleGrad(surfaceDetailSampler, uvX, dpxd.zy, dpyd.zy).rg * w.x
                + surfaceDetailOrmTexture.SampleGrad(surfaceDetailSampler, uvY, dpxd.xz, dpyd.xz).rg * w.y
                + surfaceDetailOrmTexture.SampleGrad(surfaceDetailSampler, uvZ, dpxd.xy, dpyd.xy).rg * w.z;
            float s = saturate(strength);
            occlusion *= lerp(1.0, clamp(o.r / surfaceDetailMean.x, 0.0, 1.25), s);
            roughness *= lerp(1.0, o.g / surfaceDetailMean.y, s);
        }
        if (surfaceHasDetailAlbedo != 0) {
            float b = dot(surfaceDetailAlbedoTexture.SampleGrad(surfaceDetailSampler, uvX, dpxd.zy, dpyd.zy).rgb, rec709) * w.x
                + dot(surfaceDetailAlbedoTexture.SampleGrad(surfaceDetailSampler, uvY, dpxd.xz, dpyd.xz).rgb, rec709) * w.y
                + dot(surfaceDetailAlbedoTexture.SampleGrad(surfaceDetailSampler, uvZ, dpxd.xy, dpyd.xy).rgb, rec709) * w.z;
            // 比均值亮的部分逐渐压缩（两倍均值得 1.5，始终低于 2），免得照片碎石图的亮点把颜色冲白；暗侧保持线性。
            float r = b / surfaceDetailAlbedoMean;
            if (r > 1.0) r = 1.0 + (r - 1.0) / r;
            albedo *= lerp(1.0, r, saturate(strength));
        }
    }
    // 天在上、地在下：环境光跟随最终法线比几何法线多（或少）朝天的程度；平法线时不变。
    float hemi = clamp(1.0 + 0.5 * (n.z - geometric.z), 0.0, 2.0);
    roughness = clamp(roughness, 0.045, 1.0);
    metal = saturate(metal);
    float3 l = modelTowardLight;
    float ndl = saturate(dot(n, l));
    float ndv = max(dot(n, v), 1e-3);
    float3 h = l + v;
    h = dot(h, h) > 1e-12 ? normalize(h) : n;
    float ndh = saturate(dot(n, h));
    float a = roughness * roughness, a2 = a * a;
    float dd = ndh * ndh * (a2 - 1.0) + 1.0;
    float d = a2 / (3.14159265 * dd * dd);
    float visibility = 0.5 / (ndl * sqrt(ndv * ndv * (1.0 - a2) + a2) + ndv * sqrt(ndl * ndl * (1.0 - a2) + a2) + 1e-5);
    float3 f0 = lerp(float3(0.04, 0.04, 0.04), albedo, metal);
    float3 f = f0 + (1.0 - f0) * pow(1.0 - saturate(dot(v, h)), 5.0);
    float3 diffuse = saturate(modelAmbient * occlusion * hemi + modelDiffuse * ndl * (1.0 - metal));
    float3 highlight = 3.14159265 * d * visibility * f * ndl * modelDiffuse * surfaceSpecular;
    float2 environment = SurfaceEnvironment(roughness, ndv);
    float3 sky = modelAmbient * occlusion * (f0 * environment.x + environment.y) * surfaceSpecular;
    return albedo * diffuse + highlight + sky;
}
float4 PSModel(ModelOutput input) : SV_TARGET {
    // 表面材质的导数在任何 discard 之前取，采样一律用显式梯度。
    float3 dpx = ddx(input.world), dpy = ddy(input.world);
    float2 duvx = ddx(input.uv), duvy = ddy(input.uv);
    float4 texel = layerTextured != 0 ? modelTexture.Sample(modelSampler, input.uv) : float4(1, 1, 1, 1);
    if (input.opacity <= 0.0) discard;
    // 旧路径仍在PS取原uniform，避免把静态alpha经插值改成另一条算术路径。
    float resolvedLayerAlpha = input.hasDynamicLayerAlpha != 0 ? input.resolvedLayerAlpha : layerAlpha;
    // 显式材质预览：已饱和到0的层关闭此draw，旧opaque静态alpha规则不变。
    if (input.hasDynamicLayerAlpha != 0 && resolvedLayerAlpha == 0.0) discard;
    float alpha = texel.a * resolvedLayerAlpha * saturate(input.opacity);
    // Alpha 测试与 1.27a 相同（D3DRS_ALPHAREF，比较 GREATEREQUAL）：透明层 192，混合层 4。
    if (layerFilter == 1 && alpha < 192.0 / 255.0) discard;
    if (layerFilter == 2 && alpha < 4.0 / 255.0) discard;
    // 不透明与透明测试写入不透明 alpha；混合模式的目标 alpha 由混合状态保持。
    if (layerFilter <= 1) alpha = 1.0;
    float3 color = texel.rgb * input.color;
    if (surfaceEnabled != 0) color = SurfaceShade(input, texel.rgb * input.tint, dpx, dpy, duvx, duvy);
    // 雾：普通层混向雾色；叠加层淡到 0、调制层淡到中性值，避免雾色被叠加或相乘。
    float keep = (layerFlags & 2) != 0 ? 1.0 : FogKeep(input.depth);
    if (layerFilter == 3 || layerFilter == 4) color *= keep;
    else if (layerFilter == 5) color = lerp(float3(1, 1, 1), color, keep);
    else if (layerFilter == 6) color = lerp(float3(0.5, 0.5, 0.5), color, keep);
    else color = lerp(fogColor, color, keep);
    return float4(color, alpha);
}
