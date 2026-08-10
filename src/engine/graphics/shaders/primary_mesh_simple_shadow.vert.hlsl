struct vertex_in {
    [[vk::location(0)]] float3 position : POSITION0;
};

struct push_constants {
    float4x4 object_to_light_clip;
};

[[vk::push_constant]] push_constants pc;

float4 main(vertex_in input) : SV_Position {
    return mul(pc.object_to_light_clip, float4(input.position, 1.0));
}
