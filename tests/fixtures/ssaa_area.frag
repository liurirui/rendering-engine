#version 330 core
in vec2 TexCoords;
out vec4 FragColor;

uniform sampler2D screenTexture;

void main() {
    // 参考只接受每轴 4 倍的同投影 HDR 输入。一个输出像素恰好覆盖 16 个源样本。
    const int factor = 4;
    ivec2 extent = textureSize(screenTexture, 0) / factor;
    ivec2 dst = clamp(ivec2(TexCoords * vec2(extent)), ivec2(0), extent - 1);
    ivec2 origin = dst * factor;
    vec4 sum = vec4(0.0);
    for (int y = 0; y < factor; ++y) {
        for (int x = 0; x < factor; ++x) {
            sum += texelFetch(screenTexture, origin + ivec2(x, y), 0);
        }
    }
    FragColor = sum / float(factor * factor);
}
