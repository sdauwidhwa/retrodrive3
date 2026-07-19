struct pixel_in {
    float4 position : SV_Position;
    float2 texcoord : TEXCOORD0;
};

struct lighting_frame_data {
    float4 ambient_radiance;
    float4 directional_light_direction;
    float4 directional_light_radiance;
};

struct push_constants {
    lighting_frame_data lighting;
};

[[vk::binding(0, 0)]] Texture2D<float4> g_gbuffer_albedo;
[[vk::binding(1, 0)]] Texture2D<float4> g_gbuffer_normal;
[[vk::binding(2, 0)]] Texture2D<float4> g_gbuffer_material;
[[vk::binding(3, 0)]] SamplerState g_gbuffer_sampler;
[[vk::push_constant]] push_constants pc;

float4 main(pixel_in input) : SV_Target {
    const float4 albedo_sample   = g_gbuffer_albedo.Sample(g_gbuffer_sampler, input.texcoord);
    const float3 normal          = normalize(g_gbuffer_normal.Sample(g_gbuffer_sampler, input.texcoord).xyz * 2.0 - 1.0);
    const float4 material_sample = g_gbuffer_material.Sample(g_gbuffer_sampler, input.texcoord);

    const float3 light_direction = normalize(-pc.lighting.directional_light_direction.xyz);
    const float  diffuse         = saturate(dot(normal, light_direction));
    const float3 radiance        = pc.lighting.ambient_radiance.xyz + diffuse * pc.lighting.directional_light_radiance.xyz;
    const float3 emissive        = albedo_sample.rgb * material_sample.z;

    return float4(albedo_sample.rgb * radiance + emissive, albedo_sample.a);
}
