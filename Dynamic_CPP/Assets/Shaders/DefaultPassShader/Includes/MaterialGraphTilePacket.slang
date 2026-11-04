#ifndef LX_MATERIAL_TILE_PACKET
#define LX_MATERIAL_TILE_PACKET
// Record/tile packet word y: low 24 bits are the 8x8 tile index, high 8 bits the
// record's covered 2-pixel-aligned rectangle inside that tile (four 2-bit cells:
// first x, first y, last x, last y). 24 bits address a 16384x16384 view.
static const uint kLXTilePacketTileMask = 0x00ffffffu;

uint LXTilePacketEncode(uint tile, uint2 firstPixel, uint2 lastPixel)
{
    const uint2 first = firstPixel >> 1u;
    const uint2 last = lastPixel >> 1u;
    return (tile & kLXTilePacketTileMask) | (first.x << 24u) | (first.y << 26u) | (last.x << 28u) | (last.y << 30u);
}
uint LXTilePacketTile(uint word)
{
    return word & kLXTilePacketTileMask;
}
// Half-open pixel bounds relative to the tile origin, in 2-pixel steps so each
// rasterized 2x2 quad matches the full-tile quads.
void LXTilePacketBounds(uint word, out uint2 first, out uint2 end)
{
    first = uint2((word >> 24u) & 3u, (word >> 26u) & 3u) * 2u;
    end = (uint2((word >> 28u) & 3u, (word >> 30u) & 3u) + 1u) * 2u;
}
#endif
