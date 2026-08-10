struct pixel_in {
    float4 position : SV_Position;
    float2 texcoord : TEXCOORD0;
};

struct lighting_frame_data {
    float4 ambient_radiance;
    float4 directional_light_direction;
    float4 directional_light_radiance;
};

struct resolve_frame_constants {
    float4x4             inverse_view_projection;
    float4               camera_render_position;
    lighting_frame_data  lighting;
    float4               fog_color;
    float4               fog_params;
    float4x4             render_to_shadow_clip[3];
    float4               shadow_cascade_splits;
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
[[vk::binding(6, 0)]] Texture2D<float>  g_shadow_depth_0;
[[vk::binding(7, 0)]] Texture2D<float>  g_shadow_depth_1;
[[vk::binding(8, 0)]] Texture2D<float>  g_shadow_depth_2;
[[vk::binding(9, 0)]] SamplerComparisonState g_shadow_sampler;
[[vk::binding(10, 0)]] ConstantBuffer<resolve_frame_constants> g_frame;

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

static const uint  k_shading_type_id_none = 0xFFFFu;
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

float sample_shadow_cascade(uint cascade, float3 render_position) {
    const float4 shadow_position_h = mul(g_frame.render_to_shadow_clip[cascade], float4(render_position, 1.0));
    const float3 shadow_ndc        = shadow_position_h.xyz / shadow_position_h.w;
    const float2 shadow_uv         = shadow_ndc.xy * float2(0.5, -0.5) + 0.5;
    if (shadow_ndc.z <= 0.0 || shadow_ndc.z >= 1.0 || any(shadow_uv <= 0.0) || any(shadow_uv >= 1.0))
        return 1.0;

    uint width;
    uint height;
    if (cascade == 0)
        g_shadow_depth_0.GetDimensions(width, height);
    else if (cascade == 1)
        g_shadow_depth_1.GetDimensions(width, height);
    else
        g_shadow_depth_2.GetDimensions(width, height);
    const float2 texel = rcp(float2(width, height));

    float visibility = 0.0;
    [unroll]
    for (int y = -1; y <= 1; ++y) {
        [unroll]
        for (int x = -1; x <= 1; ++x) {
            const float2 offset = float2(x, y) * texel;
            if (cascade == 0)
                visibility += g_shadow_depth_0.SampleCmpLevelZero(g_shadow_sampler, shadow_uv + offset, shadow_ndc.z);
            else if (cascade == 1)
                visibility += g_shadow_depth_1.SampleCmpLevelZero(g_shadow_sampler, shadow_uv + offset, shadow_ndc.z);
            else
                visibility += g_shadow_depth_2.SampleCmpLevelZero(g_shadow_sampler, shadow_uv + offset, shadow_ndc.z);
        }
    }
    return visibility / 9.0;
}

float directional_shadow(float3 render_position, float camera_distance) {
    uint cascade = camera_distance <= g_frame.shadow_cascade_splits.x ? 0u
                 : camera_distance <= g_frame.shadow_cascade_splits.y ? 1u
                                                                       : 2u;
    float visibility = sample_shadow_cascade(cascade, render_position);
    if (cascade < 2) {
        const float split_start = cascade == 0 ? 0.0 : g_frame.shadow_cascade_splits[cascade - 1];
        const float split_end   = g_frame.shadow_cascade_splits[cascade];
        const float blend       = saturate((camera_distance - lerp(split_start, split_end, 0.9)) / max(split_end * 0.1, 1.0));
        if (blend > 0.0)
            visibility = lerp(visibility, sample_shadow_cascade(cascade + 1, render_position), blend);
    }
    return visibility;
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
        return float4(g_frame.fog_color.rgb, 1.0);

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
    const float4 render_position_h = mul(g_frame.inverse_view_projection, float4(ndc_xy, depth, 1.0));
    const float3 render_position   = render_position_h.xyz / render_position_h.w;

    const float3 camera_delta      = g_frame.camera_render_position.xyz - render_position;
    const float  camera_distance   = length(camera_delta);
    const float3 view_direction    = camera_delta / max(camera_distance, 1.0e-6);
    const float3 light_direction   = normalize(-g_frame.lighting.directional_light_direction.xyz);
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

    const float shadow        = directional_shadow(render_position, camera_distance);
    const float3 direct_light = (diffuse_color / k_pi + specular) * g_frame.lighting.directional_light_radiance.xyz * n_dot_l * shadow;
    const float3 ambient      = g_frame.lighting.ambient_radiance.xyz * base_color.rgb * (1.0 - metallic);
    const float3 emissive     = base_color.rgb * factors.emissive_strength;

    const float3 lit_color = ambient + direct_light + emissive;
    const float density    = max(g_frame.fog_params.x, 0.0);
    const float power      = max(g_frame.fog_params.y, 0.01);
    const float minimum_transmittance = saturate(g_frame.fog_params.z);
    const float transmittance = max(minimum_transmittance, exp(-pow(camera_distance * density, power)));
    return float4(lerp(g_frame.fog_color.rgb, lit_color, transmittance), base_color.a);
}
