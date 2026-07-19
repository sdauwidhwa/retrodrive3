struct vertex_out {
    float4 position : SV_Position;
    float2 texcoord : TEXCOORD0;
};

vertex_out main(uint vertex_id : SV_VertexID) {
    const float2 texcoord = float2((vertex_id << 1) & 2, vertex_id & 2);

    vertex_out output;
    output.position = float4(texcoord * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    output.texcoord = texcoord;
    return output;
}
