[shader("vertex")]
float4 main(uint index : SV_VulkanVertexID) : SV_Position {
    float2 xy = float2((index << 1) & 2, index & 2);
    return float4(xy * 2. - 1., 0., 1.);
}
