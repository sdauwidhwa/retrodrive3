struct p_in {
    float4 pos   : SV_Position;
    float3 color : COLOR0;
};

float4 main(p_in pin) : SV_Target {
    return float4(pin.color, 1.0);
}
