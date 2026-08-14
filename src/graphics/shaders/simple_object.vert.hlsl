struct vertex_in {
    float3 position : POSITION0;
    float4 color    : COLOR0;
    float2 texcoord : TEXCOORD0;
};

struct vertex_out {
    float4 position : SV_Position;
    float4 color    : COLOR0;
    float2 texcoord : TEXCOORD0;
};

struct push_constants {
    float4x4 object_to_clip;
    float4   color;
};

[[vk::push_constant]] push_constants pc;

vertex_out main(vertex_in input) {
    vertex_out output;
    output.position = mul(pc.object_to_clip, float4(input.position, 1.0));
    output.color    = input.color * pc.color;
    output.texcoord = input.texcoord;
    return output;
}
