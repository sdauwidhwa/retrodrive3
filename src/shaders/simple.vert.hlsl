struct v_out {
    float4 pos   : SV_Position;
    float3 color : COLOR0;
};

static const float2 g_positions[] = {
    float2( 0.0, -0.65),
    float2( 0.6,  0.55),
    float2(-0.6,  0.55),
};

static const float3 g_colors[] = {
    float3(0.95, 0.25, 0.20),
    float3(0.20, 0.85, 0.35),
    float3(0.20, 0.45, 1.00),
};

v_out main(uint vertex_id : SV_VertexID) {
    v_out o;
    o.pos   = float4(g_positions[vertex_id], 0.0, 1.0);
    o.color = 1- g_colors[vertex_id];
    return o;
}
