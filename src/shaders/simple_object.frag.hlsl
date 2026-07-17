struct pixel_in {
    float4 position : SV_Position;
    float4 color    : COLOR0;
};

float4 main(pixel_in input) : SV_Target {
    return input.color;
}
