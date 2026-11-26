#version 450
/* Glow resolve (ge_gpu.c glow_resolve): the glow buffer, an upscaled render target the game
 * reads through a palette (CLUT16 over its 4444 pixels), turned into a 1x RGBA image once per
 * frame. Texel t holds what psp.frag's one-point low-res read (flags 2048|8192) computes for
 * that 1x block: the palette entry of the target pixel at the block's centre. The full-screen
 * composite then samples this image with plain bilinear filtering, which is the same blend of
 * neighbouring blocks psp.frag did by hand -- one read a pixel instead of four plus four palette
 * reads. Same push constants as psp.frag (texsize.xy = target 1x size, depal = palette state). */
layout(location = 0) out vec4 o_color;

layout(set = 0, binding = 0) uniform sampler2D u_tex;
layout(set = 1, binding = 0) uniform sampler2D u_clut;

layout(push_constant) uniform PC {
    ivec4 cfg;
    vec4  texenv;
    vec4  fogcol;
    vec4  texsize;
    ivec4 depal;
} pc;

/* psp.frag depal_texel, unchanged */
vec4 depal_texel(ivec2 p) {
    p = clamp(p, ivec2(0), textureSize(u_tex, 0) - 1);
    uvec4 c = uvec4(texelFetch(u_tex, p, 0) * 255.0 + 0.5);
    int sf = pc.depal.x & 3;
    uint raw;
    if (sf == 3)      raw = c.r | (c.g << 8) | (c.b << 16) | (c.a << 24);
    else if (sf == 2) raw = (c.r >> 4) | ((c.g >> 4) << 4) | ((c.b >> 4) << 8) | ((c.a >> 4) << 12);
    else if (sf == 1) raw = (c.r >> 3) | ((c.g >> 3) << 5) | ((c.b >> 3) << 10) | ((c.a >> 7) << 15);
    else              raw = (c.r >> 3) | ((c.g >> 2) << 5) | ((c.b >> 3) << 11);
    uint shift = uint(pc.depal.y) & 31u, mask = (uint(pc.depal.y) >> 8) & 255u;
    uint start = (uint(pc.depal.y) >> 16) & 0x1FFu;
    bool c32 = ((pc.depal.x >> 4) & 3) == 3;
    uint idx = ((raw >> shift) & mask) | (start & (c32 ? 0xFFu : 0x1FFu));
    idx &= c32 ? 511u : 1023u;
    return texelFetch(u_clut, ivec2(int(idx), pc.depal.z), 0);
}

void main() {
    vec2 t = floor(gl_FragCoord.xy);                       /* 1x texel of the target */
    vec2 sc = vec2(textureSize(u_tex, 0)) / pc.texsize.xy;  /* target pixels per 1x texel */
    o_color = depal_texel(ivec2((t + 0.5) * sc));
}
