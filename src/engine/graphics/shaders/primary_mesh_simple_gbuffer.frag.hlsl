struct pixel_in {
    float4 position      : SV_Position;
    float3 world_normal  : NORMAL0;
    float4 world_tangent : TANGENT0;
    float2 texcoord      : TEXCOORD0;
    float4 color         : COLOR0;
};

struct pixel_out {
    float4 albedo   : SV_Target0;
    float4 normal   : SV_Target1;
    float4 material : SV_Target2;
};

// material_factors: x = metallic_factor, y = roughness_factor, z = normal_scale, w = emissive_strength.
struct push_constants {
    float4x4 object_to_clip;
    float4x4 object_to_world;
    float4   base_color_factor;
    float4   material_factors;
};

[[vk::binding(0, 0)]] Texture2D<float4> g_base_color_texture;
[[vk::binding(1, 0)]] Texture2D<float4> g_normal_texture;
[[vk::binding(2, 0)]] Texture2D<float4> g_metallic_roughness_texture;
[[vk::binding(3, 0)]] SamplerState g_material_sampler;
[[vk::push_constant]] push_constants pc;

pixel_out main(pixel_in input) {
    const float4 base_color = g_base_color_texture.Sample(g_material_sampler, input.texcoord) * input.color * pc.base_color_factor;

    const float3 geometric_normal = normalize(input.world_normal);
    // Re-orthogonalize per pixel: interpolation across the triangle can leave the tangent
    // slightly non-perpendicular to the (also interpolated) normal.
    const float3 tangent   = normalize(input.world_tangent.xyz - geometric_normal * dot(geometric_normal, input.world_tangent.xyz));
    const float3 bitangent = cross(geometric_normal, tangent) * input.world_tangent.w;

    const float3 tangent_space_normal = g_normal_texture.Sample(g_material_sampler, input.texcoord).xyz * 2.0 - 1.0;
    const float3 scaled_normal        = normalize(float3(tangent_space_normal.xy * pc.material_factors.z, tangent_space_normal.z));
    const float3 world_normal = normalize(scaled_normal.x * tangent + scaled_normal.y * bitangent + scaled_normal.z * geometric_normal);

    // glTF metallicRoughnessTexture packs roughness in G and metalness in B.
    const float4 metallic_roughness_sample = g_metallic_roughness_texture.Sample(g_material_sampler, input.texcoord);
    const float  roughness                 = saturate(pc.material_factors.y * metallic_roughness_sample.g);
    const float  metallic                  = saturate(pc.material_factors.x * metallic_roughness_sample.b);

    pixel_out output;
    output.albedo   = base_color;
    output.normal   = float4(world_normal * 0.5 + 0.5, 1.0);
    output.material = float4(metallic, roughness, pc.material_factors.w, 1.0);
    return output;
}
