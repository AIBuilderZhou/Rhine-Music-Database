vec2 archiveSpineAtlasUv(sampler2D atlas, float index, vec2 uv) {
    // The grid stays 64 × 8 when the CPU changes tile resolution.
    vec2 atlasSize = vec2(textureSize(atlas, 0));
    vec2 tileSize = atlasSize / vec2(64.0, 8.0);
    float slot = floor(index + 0.5);
    vec2 tile = vec2(mod(slot, 64.0), floor(slot / 64.0)) * tileSize;
    // Sample between the first and last texel centers to keep adjacent tiles separate.
    vec2 texel = vec2(uv.x, 1.0 - uv.y) * (tileSize - 1.0) + 0.5;
    return (tile + texel) / atlasSize;
}
