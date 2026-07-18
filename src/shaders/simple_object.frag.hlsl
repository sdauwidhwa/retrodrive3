struct pixel_in {
    float4 position : SV_Position;
    float4 color    : COLOR0;
    float2 texcoord : TEXCOORD0;
};

[[vk::binding(0, 0)]] Texture2D<float4> g_texture;
[[vk::binding(1, 0)]] SamplerState g_sampler;

float4 main(pixel_in input) : SV_Target {
    return g_texture.Sample(g_sampler, input.texcoord) * input.color;
}
