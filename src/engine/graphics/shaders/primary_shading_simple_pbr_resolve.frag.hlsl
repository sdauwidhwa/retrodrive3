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
    float4x4             inverse_view_projection;
    float4               camera_world_position;
    lighting_frame_data  lighting;
};

[[vk::binding(0, 0)]] Texture2D<float4> g_gbuffer_albedo;
[[vk::binding(1, 0)]] Texture2D<float4> g_gbuffer_normal;
[[vk::binding(2, 0)]] Texture2D<float4> g_gbuffer_material;
[[vk::binding(3, 0)]] Texture2D<float>  g_gbuffer_depth;
[[vk::binding(4, 0)]] SamplerState g_gbuffer_sampler;
[[vk::push_constant]] push_constants pc;

static const float k_pi = 3.14159265359;

float3 fresnel_schlick(float cos_theta, float3 f0) {
    return f0 + (1.0 - f0) * pow(saturate(1.0 - cos_theta), 5.0);
}

float distribution_ggx(float n_dot_h, float roughness) {
    const float alpha       = roughness * roughness;
    const float alpha2      = alpha * alpha;
    const float denominator = (n_dot_h * n_dot_h) * (alpha2 - 1.0) + 1.0;
    return alpha2 / max(k_pi * denominator * denominator, 1e-6);
}

float geometry_smith_ggx(float n_dot_v, float n_dot_l, float roughness) {
    const float k     = ((roughness + 1.0) * (roughness + 1.0)) / 8.0;
    const float ggx_v = n_dot_v / (n_dot_v * (1.0 - k) + k);
    const float ggx_l = n_dot_l / (n_dot_l * (1.0 - k) + k);
    return ggx_v * ggx_l;
}

float4 main(pixel_in input) : SV_Target {
    const float4 albedo_sample   = g_gbuffer_albedo.Sample(g_gbuffer_sampler, input.texcoord);
    const float3 normal          = normalize(g_gbuffer_normal.Sample(g_gbuffer_sampler, input.texcoord).xyz * 2.0 - 1.0);
    const float4 material_sample = g_gbuffer_material.Sample(g_gbuffer_sampler, input.texcoord);
    const float  depth           = g_gbuffer_depth.Sample(g_gbuffer_sampler, input.texcoord).r;

    const float metallic  = material_sample.x;
    const float roughness = clamp(material_sample.y, 0.045, 1.0);

    // Reconstruct the world-space position of this pixel from depth using the same NDC mapping
    // the fullscreen-triangle vertex shader used to build its clip-space position.
    const float2 ndc_xy         = input.texcoord * float2(2.0, -2.0) + float2(-1.0, 1.0);
    const float4 world_position_h = mul(pc.inverse_view_projection, float4(ndc_xy, depth, 1.0));
    const float3 world_position = world_position_h.xyz / world_position_h.w;

    const float3 view_direction  = normalize(pc.camera_world_position.xyz - world_position);
    const float3 light_direction = normalize(-pc.lighting.directional_light_direction.xyz);
    const float3 half_vector     = normalize(view_direction + light_direction);

    const float n_dot_v = saturate(dot(normal, view_direction));
    const float n_dot_l = saturate(dot(normal, light_direction));
    const float n_dot_h = saturate(dot(normal, half_vector));
    const float v_dot_h = saturate(dot(view_direction, half_vector));

    // Dielectrics reflect ~4% at normal incidence; metals tint their (specular-only) reflectance
    // with the base color instead.
    const float3 f0            = lerp(float3(0.04, 0.04, 0.04), albedo_sample.rgb, metallic);
    const float3 fresnel       = fresnel_schlick(v_dot_h, f0);
    const float  distribution  = distribution_ggx(n_dot_h, roughness);
    const float  geometry      = geometry_smith_ggx(n_dot_v, n_dot_l, roughness);
    const float3 specular      = (distribution * geometry * fresnel) / max(4.0 * n_dot_v * n_dot_l, 1e-4);
    const float3 diffuse_color = albedo_sample.rgb * (1.0 - metallic) * (1.0 - fresnel);

    const float3 direct_light = (diffuse_color / k_pi + specular) * pc.lighting.directional_light_radiance.xyz * n_dot_l;
    const float3 ambient      = pc.lighting.ambient_radiance.xyz * albedo_sample.rgb * (1.0 - metallic);
    const float3 emissive     = albedo_sample.rgb * material_sample.z;

    return float4(ambient + direct_light + emissive, albedo_sample.a);
}
