struct pixel_in {
    float4 position     : SV_Position;
    float3 world_normal : NORMAL0;
    float2 texcoord     : TEXCOORD0;
    float4 color        : COLOR0;
};

struct pixel_out {
    float4 albedo   : SV_Target0;
    float4 normal   : SV_Target1;
    float4 material : SV_Target2;
};

struct push_constants {
    float4x4 object_to_clip;
    float4x4 object_to_world;
    float4   base_color_factor;
    float4   material_factors;
};

[[vk::binding(0, 0)]] Texture2D<float4> g_base_color_texture;
[[vk::binding(1, 0)]] SamplerState g_base_color_sampler;
[[vk::push_constant]] push_constants pc;

pixel_out main(pixel_in input) {
    const float4 base_color = g_base_color_texture.Sample(g_base_color_sampler, input.texcoord) * input.color * pc.base_color_factor;
    const float3 normal     = normalize(input.world_normal) * 0.5 + 0.5;

    pixel_out output;
    output.albedo   = base_color;
    output.normal   = float4(normal, 1.0);
    output.material = float4(pc.material_factors.x, pc.material_factors.y, pc.material_factors.w, 1.0);
    return output;
}
