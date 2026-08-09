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
    float4               camera_render_position;
    lighting_frame_data  lighting;
};

// material_factors mirrors primary_pbr_material_factors (shading_simple_pbr.hpp): the values
// travel with material_id instead of being baked into the G-buffer per object.
struct material_factors {
    float4 base_color_factor;
    float  metallic_factor;
    float  roughness_factor;
    float  normal_scale;
    float  emissive_strength;
};

// Set 0: G-buffer reads — only ids + raw interpolated surface attributes + depth. No material
// texture is ever bound here; fetched via .Load at the exact integer pixel coordinate so no
// sampler is needed for this set.
[[vk::binding(0, 0)]] Texture2D<uint2>  g_gbuffer_ids;
[[vk::binding(1, 0)]] Texture2D<float4> g_gbuffer_normal;
[[vk::binding(2, 0)]] Texture2D<float4> g_gbuffer_tangent;
[[vk::binding(3, 0)]] Texture2D<float2> g_gbuffer_texcoord;
[[vk::binding(4, 0)]] Texture2D<float4> g_gbuffer_color;
[[vk::binding(5, 0)]] Texture2D<float>  g_gbuffer_depth;

// Set 1: bindless material atlas. material_id (from the G-buffer ids channel) indexes straight
// into these arrays — the base color / normal / metallic-roughness textures are fetched here,
// once per visible pixel, instead of during the (possibly overdrawn) G-buffer pass. Each texture
// array has its own same-indexed sampler array (rather than everyone sharing one fixed sampler) so
// every material's own gpu_texture sampler (mip/anisotropy tuned to that texture) reaches the
// shader. Ideally each pair would be one combined-image-sampler descriptor per array element via
// vk::combinedImageSampler, but DXC cannot compile that attribute against a resource array
// (confirmed compiler limitation: https://github.com/microsoft/DirectXShaderCompiler/issues/4988)
// — so texture and sampler stay two same-indexed bindings instead of one combined descriptor.
static const uint k_max_materials = 512;
[[vk::binding(0, 1)]] Texture2D<float4> g_material_base_color[k_max_materials];
[[vk::binding(1, 1)]] SamplerState      g_material_base_color_sampler[k_max_materials];
[[vk::binding(2, 1)]] Texture2D<float4> g_material_normal[k_max_materials];
[[vk::binding(3, 1)]] SamplerState      g_material_normal_sampler[k_max_materials];
[[vk::binding(4, 1)]] Texture2D<float4> g_material_metallic_roughness[k_max_materials];
[[vk::binding(5, 1)]] SamplerState      g_material_metallic_roughness_sampler[k_max_materials];
[[vk::binding(6, 1)]] StructuredBuffer<material_factors> g_material_factors;

[[vk::push_constant]] push_constants pc;

static const uint  k_shading_type_id_none = 0xFFFFu;
static const float3 k_background_color    = float3(0.015, 0.02, 0.04);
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

// Only one shading kind exists today (simple_pbr); the early-out above plus this single body is
// the whole "switch" — future shading kinds would each fetch only the channels/textures they
// actually need for a pixel of that kind.
float4 main(pixel_in input) : SV_Target {
    const int3  pixel_coord = int3(int2(input.position.xy), 0);
    const uint2 ids         = g_gbuffer_ids.Load(pixel_coord);
    const uint  shading_type_id = ids.x;
    const uint  material_id     = ids.y;

    if (shading_type_id == k_shading_type_id_none)
        return float4(k_background_color, 1.0);

    const float depth = g_gbuffer_depth.Load(pixel_coord);

    const float3 geometric_normal   = normalize(g_gbuffer_normal.Load(pixel_coord).xyz);
    const float  tangent_handedness = g_gbuffer_normal.Load(pixel_coord).w;
    const float3 render_tangent     = normalize(g_gbuffer_tangent.Load(pixel_coord).xyz);
    const float2 texcoord           = g_gbuffer_texcoord.Load(pixel_coord);
    const float4 vertex_color       = g_gbuffer_color.Load(pixel_coord);

    const float3 tangent   = normalize(render_tangent - geometric_normal * dot(geometric_normal, render_tangent));
    const float3 bitangent = cross(geometric_normal, tangent) * tangent_handedness;

    const material_factors factors = g_material_factors[material_id];
    const uint              tex    = NonUniformResourceIndex(material_id);

    const float4 base_color = g_material_base_color[tex].Sample(g_material_base_color_sampler[tex], texcoord) * vertex_color * factors.base_color_factor;

    const float3 tangent_space_normal = g_material_normal[tex].Sample(g_material_normal_sampler[tex], texcoord).xyz * 2.0 - 1.0;
    const float3 scaled_normal        = normalize(float3(tangent_space_normal.xy * factors.normal_scale, tangent_space_normal.z));
    const float3 normal = normalize(scaled_normal.x * tangent + scaled_normal.y * bitangent + scaled_normal.z * geometric_normal);

    // glTF metallicRoughnessTexture packs roughness in G and metalness in B.
    const float4 metallic_roughness_sample = g_material_metallic_roughness[tex].Sample(g_material_metallic_roughness_sampler[tex], texcoord);
    const float  roughness                 = clamp(factors.roughness_factor * metallic_roughness_sample.g, 0.045, 1.0);
    const float  metallic                  = saturate(factors.metallic_factor * metallic_roughness_sample.b);

    // Reconstruct the render-relative position of this pixel from depth using the same NDC mapping
    // the fullscreen-triangle vertex shader used to build its clip-space position.
    const float2 ndc_xy           = input.texcoord * float2(2.0, -2.0) + float2(-1.0, 1.0);
    const float4 render_position_h = mul(pc.inverse_view_projection, float4(ndc_xy, depth, 1.0));
    const float3 render_position   = render_position_h.xyz / render_position_h.w;

    const float3 view_direction  = normalize(pc.camera_render_position.xyz - render_position);
    const float3 light_direction = normalize(-pc.lighting.directional_light_direction.xyz);
    const float3 half_vector     = normalize(view_direction + light_direction);

    const float n_dot_v = saturate(dot(normal, view_direction));
    const float n_dot_l = saturate(dot(normal, light_direction));
    const float n_dot_h = saturate(dot(normal, half_vector));
    const float v_dot_h = saturate(dot(view_direction, half_vector));

    // Dielectrics reflect ~4% at normal incidence; metals tint their (specular-only) reflectance
    // with the base color instead.
    const float3 f0            = lerp(float3(0.04, 0.04, 0.04), base_color.rgb, metallic);
    const float3 fresnel       = fresnel_schlick(v_dot_h, f0);
    const float  distribution  = distribution_ggx(n_dot_h, roughness);
    const float  geometry      = geometry_smith_ggx(n_dot_v, n_dot_l, roughness);
    const float3 specular      = (distribution * geometry * fresnel) / max(4.0 * n_dot_v * n_dot_l, 1e-4);
    const float3 diffuse_color = base_color.rgb * (1.0 - metallic) * (1.0 - fresnel);

    const float3 direct_light = (diffuse_color / k_pi + specular) * pc.lighting.directional_light_radiance.xyz * n_dot_l;
    const float3 ambient      = pc.lighting.ambient_radiance.xyz * base_color.rgb * (1.0 - metallic);
    const float3 emissive     = base_color.rgb * factors.emissive_strength;

    return float4(ambient + direct_light + emissive, base_color.a);
}
