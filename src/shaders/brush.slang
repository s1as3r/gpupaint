// compute shader paintbrush

[[vk::binding(0, 0)]]
[[vk::image_format("rgba8")]]
RWTexture2D<float4> u_canvas;

[[vk::binding(1, 0)]]
[[vk::image_format("rgba8")]]
RWTexture2D<float4> u_base; // pre-stroke canvas, read-only

struct PaintPushConstants {
    float2 prev_pos;    // previous mouse position in canvas pixels
    float2 curr_pos;    // current mouse position in canvas pixels
    float4 color;       // brush rgba
    float  radius;      // brush radius in canvas pixels
    uint   mode;        // 0 = paint, 1 = erase
    uint   canvas_w;
    uint   canvas_h;
};

[[vk::push_constant]]
ConstantBuffer<PaintPushConstants> pc;

[shader("compute")]
[numthreads(8, 8, 1)]
void cs_paint(uint3 tid : SV_DispatchThreadID) {
    if (tid.x >= pc.canvas_w || tid.y >= pc.canvas_h) {
        return;
    }

    float2 p = float2(tid.xy) + 0.5;
    float2 pa = p - pc.prev_pos;
    float2 ba = pc.curr_pos - pc.prev_pos;
    float h = saturate(dot(pa, ba) / max(dot(ba, ba), 1e-6));
    float2 d = pa - ba * h;

    if (dot(d, d) > pc.radius * pc.radius) {
        return;
    }

    if (pc.mode == 1) {
        // eraser
        u_canvas[tid.xy] = 0.0;
    } else {
        // paint
        float src_a = saturate(pc.color.a);
        float4 base = u_base[tid.xy];
        float out_a = src_a + base.a * (1.0 - src_a);
        float3 rgb = pc.color.rgb * src_a + base.rgb * base.a * (1.0 - src_a);
        u_canvas[tid.xy] = float4(rgb / max(out_a, 1e-6), out_a);
    }
}
