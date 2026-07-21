struct vertex_in {
    [[vk::location(0)]] float3 position : POSITION0;
    [[vk::location(1)]] float3 normal   : NORMAL0;
    [[vk::location(2)]] float4 tangent  : TANGENT0;
    [[vk::location(3)]] float2 texcoord : TEXCOORD0;
    [[vk::location(4)]] float4 color    : COLOR0;
};

struct vertex_out {
    float4 position      : SV_Position;
    float3 world_normal  : NORMAL0;
    float4 world_tangent : TANGENT0;
    float2 texcoord      : TEXCOORD0;
    float4 color         : COLOR0;
};

struct push_constants {
    float4x4 object_to_clip;
    float4x4 object_to_world;
    float4   base_color_factor;
    float4   material_factors;
};

[[vk::push_constant]] push_constants pc;

vertex_out main(vertex_in input) {
    vertex_out output;
    output.position      = mul(pc.object_to_clip, float4(input.position, 1.0));
    output.world_normal  = normalize(mul((float3x3)pc.object_to_world, input.normal));
    output.world_tangent = float4(normalize(mul((float3x3)pc.object_to_world, input.tangent.xyz)), input.tangent.w);
    output.texcoord      = input.texcoord;
    output.color         = input.color;
    return output;
}
