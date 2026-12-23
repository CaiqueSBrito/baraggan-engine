#include "light.slang"
[[vk::binding(8)]] Sampler2D<float4> depthMap;

[shader("fragment")]
float2 main(float4 position : SV_Position, [[vk::location(0)]] float4 before) : SV_Target0 {
    // Só a superfície que ficou à vista grava o próprio movimento.
    float here = linearDepth(position.z);
    float seen = linearDepth(depthMap.Load(int3(int2(position.xy),0)).r);
    if (abs(here - seen) > .002 * here || before.w <= 0.) discard;
    return before.xy * (.5/before.w) + .5 - position.xy / frame.screen.xy;
}
