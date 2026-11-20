struct vertex_in {
    [[vk::location(0)]] float3 position : POSITION0;
    [[vk::location(1)]] float3 normal   : NORMAL0;
    [[vk::location(2)]] float4 tangent  : TANGENT0;
    [[vk::location(3)]] float2 texcoord : TEXCOORD0;
    [[vk::location(4)]] float4 color    : COLOR0;
    [[vk::location(5)]] uint   material_slot : TEXCOORD1;
};

struct vertex_out {
    float4 position      : SV_Position;
    float3 render_normal  : NORMAL0;
    float4 render_tangent : TANGENT0;
    float2 texcoord      : TEXCOORD0;
    float4 color         : COLOR0;
    nointerpolation uint material_slot : TEXCOORD1;
};

struct push_constants {
    float4x4 object_to_clip;
    float4x4 object_to_render;
    uint     shading_type_id;
    uint     material_id;
};

[[vk::push_constant]] push_constants pc;

float3 normalize_or(float3 value, float3 fallback) {
    const float length_squared = dot(value, value);
    return length_squared > 1e-20 ? value * rsqrt(length_squared) : fallback;
}

vertex_out main(vertex_in input) {
    const float3x3 linear_transform = (float3x3)pc.object_to_render;
    const float3 column0 = float3(linear_transform[0][0], linear_transform[1][0], linear_transform[2][0]);
    const float3 column1 = float3(linear_transform[0][1], linear_transform[1][1], linear_transform[2][1]);
    const float3 column2 = float3(linear_transform[0][2], linear_transform[1][2], linear_transform[2][2]);

    // The cofactor columns are determinant(linear_transform) * inverse-transpose(linear_transform). Normalize removes
    // determinant magnitude; multiplying by its sign preserves outward normals under reflections.
    const float3 cofactor0 = cross(column1, column2);
    const float3 cofactor1 = cross(column2, column0);
    const float3 cofactor2 = cross(column0, column1);
    const float determinant_sign = dot(column0, cofactor0) < 0.0 ? -1.0 : 1.0;
    const float3 cofactor_normal =
        (cofactor0 * input.normal.x + cofactor1 * input.normal.y + cofactor2 * input.normal.z) * determinant_sign;
    const float3 linear_normal = mul(linear_transform, input.normal);
    const float3 render_normal = normalize_or(cofactor_normal, normalize_or(linear_normal, float3(0.0, 0.0, 1.0)));

    float3 render_tangent = mul(linear_transform, input.tangent.xyz);
    render_tangent -= render_normal * dot(render_normal, render_tangent);
    const float3 tangent_fallback = abs(render_normal.z) < 0.999
        ? normalize(cross(float3(0.0, 0.0, 1.0), render_normal))
        : float3(1.0, 0.0, 0.0);
    render_tangent = normalize_or(render_tangent, tangent_fallback);

    vertex_out output;
    output.position      = mul(pc.object_to_clip, float4(input.position, 1.0));
    output.render_normal  = render_normal;
    output.render_tangent = float4(render_tangent, input.tangent.w * determinant_sign);
    output.texcoord      = input.texcoord;
    output.color         = input.color;
    output.material_slot = input.material_slot;
    return output;
}
