#version 440

layout(std140, binding = 0) uniform BackdropBlock {
    mat4 correction;
    vec4 viewport;
    vec4 paper;
    vec4 parameters;
    vec4 palette[4];
    vec4 anchors[4];
};

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 fragColor;

vec2 liquidWarp(vec2 uv) {
    vec2 centered = uv - .5;
    float angle = .085 * sin(viewport.z * .56 + dot(centered, centered) * 14.0);
    float sine = angle * (1.0 - angle * angle / 6.0);
    float cosine = 1.0 - angle * angle / 2.0;
    vec2 rotated = vec2(cosine * centered.x - sine * centered.y, sine * centered.x + cosine * centered.y);
    vec2 flow = vec2(sin(uv.y * 4.2 + viewport.z * .53), cos(uv.x * 3.8 - viewport.z * .41)) * .045;
    return uv + (rotated - centered) + flow;
}

vec3 colorField(vec2 uv, float frost) {
    vec2 warped = liquidWarp(uv);
    vec3 weighted = vec3(0.0);
    float total = 0.0;
    vec2 reference = vec2(0.0);
    const vec3 luma = vec3(.2126, .7152, .0722);
    for (int index = 0; index < 4; ++index) {
        vec3 tint = palette[index].rgb;
        vec2 delta = warped - anchors[index].xy;
        float weight = palette[index].w / (dot(delta, delta) + .065 + .08 * frost);
        weighted += tint * weight;
        total += weight;

        // 固定锚点提供同一位置的基准亮度，防止亮色块扫过歌词时整行忽明忽暗。
        vec2 offset = uv - anchors[index].zw;
        float baseWeight = palette[index].w / (dot(offset, offset) + .105);
        reference += vec2(dot(tint, luma), 1.0) * baseWeight;
    }
    vec3 color = weighted / max(total, .001);
    float change = dot(color, luma) - reference.x / max(reference.y, .001);
    float readingArea = 1.0 - smoothstep(.22, .49, abs(uv.y - .48));
    float limit = mix(.15, .055, readingArea);
    float softened = change * limit / (limit + abs(change));
    return clamp(color + (softened - change), 0.0, 1.0);
}

// 每个 2×2 像素区间均匀分配四档舍入阈值，随机打乱顺序，避免白噪声聚团或规则网纹。
float roundingOffset(uvec2 pixel) {
    uvec2 block = pixel >> 1u;
    uint bits = block.x * 1664525u + block.y * 1013904223u;
    bits = (bits ^ (bits >> 16u)) * 2246822519u;
    bits = (bits ^ (bits >> 13u)) * 3266489917u;
    bits ^= bits >> 16u;
    // 从横、纵和对角三个奇偶位中选取两个，再随机翻转，覆盖四个阈值的所有排列。
    uint x = pixel.x & 1u;
    uint y = pixel.y & 1u;
    uint order = (bits & 65535u) % 6u;
    uvec3 parity = uvec3(x, y, x ^ y);
    uint first = parity[order / 2u];
    uint second = parity[(order / 2u + 1u + (order & 1u)) % 3u];
    uint rank = (first + 2u * second) ^ ((bits >> 16u) & 3u);
    float threshold = (float(rank) + float(bits >> 18u) / 16384.0) * .25;
    return (threshold - .5) / 255.0;
}

void main() {
    if (viewport.w < .5) {
        fragColor = vec4(paper.rgb, 1.0);
        return;
    }
    // 在控制区逐渐展宽色场，避免重复采样和硬边遮罩。
    float top = clamp(parameters.z, 0.0, 1.0);
    float frost = smoothstep(top - .09, top + .06, v_uv.y) * clamp(parameters.y, 0.0, 1.0);
    vec3 color = colorField(v_uv, frost);
    if (parameters.x > .5) {
        // 顶部以封面主色为基底，向下逐渐展开次色。
        float spread = mix(.08, 1.0, smoothstep(.24, .65, v_uv.y));
        spread *= 1.0 - .24 * smoothstep(.72, 1.0, v_uv.y);
        color = mix(palette[0].rgb, color, spread);
    }
    float vignette = 1.0 - smoothstep(.20, .82, length((v_uv - .5) * vec2(1.0, 1.18)));
    color *= mix(.94, 1.02, vignette);
    vec3 result = mix(paper.rgb, color, paper.w);
    result = mix(result, paper.rgb, frost * (parameters.x > .5 ? .055 : .11));
    fragColor = vec4(result + roundingOffset(uvec2(gl_FragCoord.xy)), 1.0);
}
