struct pixel_in {
    float4 position      : SV_Position;
    float3 world_normal  : NORMAL0;
    float4 world_tangent : TANGENT0;
    float2 texcoord      : TEXCOORD0;
    float4 color         : COLOR0;
};

// This pass never samples a material texture: it only rasterizes the interpolated surface
// attributes (normal/tangent/texcoord/color) plus two small ids (shading_type_id, material_id)
// selecting which shading model and which bindless material atlas slot apply to this pixel. The
// resolve pass fetches base color / normal map / metallic-roughness by material_id later, exactly
// once per visible pixel, instead of once per (possibly overdrawn) G-buffer fragment here.
struct pixel_out {
    uint2  ids      : SV_Target0;
    float4 normal   : SV_Target1;
    float4 tangent  : SV_Target2;
    float2 texcoord : SV_Target3;
    float4 color    : SV_Target4;
};

struct push_constants {
    float4x4 object_to_clip;
    float4x4 object_to_world;
    uint     shading_type_id;
    uint     material_id;
};

[[vk::push_constant]] push_constants pc;

pixel_out main(pixel_in input) {
    const float3 geometric_normal = normalize(input.world_normal);
    // Re-orthogonalize per pixel: interpolation across the triangle can leave the tangent
    // slightly non-perpendicular to the (also interpolated) normal.
    const float3 tangent = normalize(input.world_tangent.xyz - geometric_normal * dot(geometric_normal, input.world_tangent.xyz));

    pixel_out output;
    output.ids      = uint2(pc.shading_type_id, pc.material_id);
    output.normal   = float4(geometric_normal, input.world_tangent.w);
    output.tangent  = float4(tangent, 1.0);
    output.texcoord = input.texcoord;
    output.color    = input.color;
    return output;
}
