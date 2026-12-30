#include "ImageDecode.h"

#include "stb_image.h"

#include <cmp_core.h>

#include <cstring> // crn_decomp.h uses memcpy and memset without including it
#ifdef _MSC_VER
#pragma warning(push, 0)
#endif
#include "crunch/crn_decomp.h"
#ifdef _MSC_VER
#pragma warning(pop)
#endif

#include <algorithm>
#include <climits>
#include <utility>

namespace Hephaestus {

namespace {

enum class Block { BC1, BC2, BC3, BC4, BC5, BC7 };

constexpr uint32_t kMaxSide = 16384;

uint32_t Le32(const uint8_t* p)
{
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}

size_t BlockBytes(Block format)
{
    return format == Block::BC1 || format == Block::BC4 ? 8 : 16;
}

// `blocks` holds the top level as rows of 4x4 blocks.
void DecodeBlocks(Block format, const uint8_t* blocks, uint32_t width, uint32_t height, DecodedImage& out)
{
    out.width = width;
    out.height = height;
    out.rgba.assign(size_t(width) * height * 4, 0);
    const size_t stride = BlockBytes(format);
    for (uint32_t by = 0; by < (height + 3) / 4; ++by) {
        for (uint32_t bx = 0; bx < (width + 3) / 4; ++bx, blocks += stride) {
            unsigned char texels[64] = {};
            switch (format) {
            case Block::BC1: DecompressBlockBC1(blocks, texels); break;
            case Block::BC2: DecompressBlockBC2(blocks, texels); break;
            case Block::BC3: DecompressBlockBC3(blocks, texels); break;
            case Block::BC7: DecompressBlockBC7(blocks, texels); break;
            case Block::BC4: {
                unsigned char r[16];
                DecompressBlockBC4(blocks, r);
                for (int i = 0; i < 16; ++i) texels[i * 4] = texels[i * 4 + 1] = texels[i * 4 + 2] = r[i], texels[i * 4 + 3] = 255;
                break;
            }
            case Block::BC5: {
                unsigned char r[16], g[16];
                DecompressBlockBC5(blocks, r, g);
                for (int i = 0; i < 16; ++i) texels[i * 4] = r[i], texels[i * 4 + 1] = g[i], texels[i * 4 + 3] = 255;
                break;
            }
            }
            for (uint32_t y = 0; y < 4 && by * 4 + y < height; ++y) {
                const uint32_t columns = std::min(4u, width - bx * 4);
                std::memcpy(&out.rgba[(size_t(by * 4 + y) * width + bx * 4) * 4], &texels[y * 16], columns * 4);
            }
        }
    }
}

size_t TopLevelBytes(Block format, uint32_t width, uint32_t height)
{
    return size_t((width + 3) / 4) * ((height + 3) / 4) * BlockBytes(format);
}

bool DecodeCrn(const uint8_t* data, size_t size, DecodedImage& out, std::string& error)
{
    crnd::crn_texture_info info;
    if (size > UINT32_MAX || !crnd::crnd_get_texture_info(data, uint32_t(size), &info)) {
        error = "the CRN header is damaged";
        return false;
    }
    Block format;
    switch (info.m_format) {
    case cCRNFmtDXT1: format = Block::BC1; break;
    case cCRNFmtDXT3: format = Block::BC2; break;
    case cCRNFmtDXT5:
    case cCRNFmtDXT5_CCxY:
    case cCRNFmtDXT5_xGxR:
    case cCRNFmtDXT5_xGBR:
    case cCRNFmtDXT5_AGBR: format = Block::BC3; break;
    case cCRNFmtDXN_XY:
    case cCRNFmtDXN_YX: format = Block::BC5; break;
    case cCRNFmtDXT5A: format = Block::BC4; break;
    default:
        error = "CRN format " + std::to_string(int(info.m_format)) + " is not supported";
        return false;
    }
    if (info.m_width == 0 || info.m_height == 0 || info.m_width > kMaxSide || info.m_height > kMaxSide) {
        error = "the CRN image size is not plausible";
        return false;
    }
    crnd::crnd_unpack_context context = crnd::crnd_unpack_begin(data, uint32_t(size));
    if (!context) {
        error = "the CRN tables could not be read";
        return false;
    }
    std::vector<uint8_t> blocks(TopLevelBytes(format, info.m_width, info.m_height));
    void* faces[1] = {blocks.data()};
    const uint32_t pitch = uint32_t((info.m_width + 3) / 4 * BlockBytes(format));
    const bool unpacked = crnd::crnd_unpack_level(context, faces, uint32_t(blocks.size()), pitch, 0);
    crnd::crnd_unpack_end(context);
    if (!unpacked) {
        error = "the CRN top level could not be unpacked";
        return false;
    }
    DecodeBlocks(format, blocks.data(), info.m_width, info.m_height, out);
    return true;
}

bool DecodeDds(const uint8_t* data, size_t size, DecodedImage& out, std::string& error)
{
    if (size < 128 || Le32(data + 4) != 124) {
        error = "the DDS header is truncated";
        return false;
    }
    const uint32_t height = Le32(data + 12), width = Le32(data + 16);
    const uint32_t pfFlags = Le32(data + 80), bits = Le32(data + 88);
    const char* fourCC = reinterpret_cast<const char*>(data + 84);
    if (width == 0 || height == 0 || width > kMaxSide || height > kMaxSide) {
        error = "the DDS image size is not plausible";
        return false;
    }
    size_t offset = 128;
    int block = -1; // a Block, or -1 for uncompressed
    bool bgra = false;
    if (pfFlags & 0x4) {
        if (std::memcmp(fourCC, "DX10", 4) == 0) {
            if (size < 148) {
                error = "the DDS DX10 header is truncated";
                return false;
            }
            offset = 148;
            switch (Le32(data + 128)) {
            case 71: case 72: block = int(Block::BC1); break;
            case 74: case 75: block = int(Block::BC2); break;
            case 77: case 78: block = int(Block::BC3); break;
            case 80: block = int(Block::BC4); break;
            case 83: block = int(Block::BC5); break;
            case 98: case 99: block = int(Block::BC7); break;
            case 28: case 29: break;
            case 87: case 91: bgra = true; break;
            default:
                error = "DXGI format " + std::to_string(Le32(data + 128)) + " is not supported";
                return false;
            }
        } else if (!std::memcmp(fourCC, "DXT1", 4)) block = int(Block::BC1);
        else if (!std::memcmp(fourCC, "DXT2", 4) || !std::memcmp(fourCC, "DXT3", 4)) block = int(Block::BC2);
        else if (!std::memcmp(fourCC, "DXT4", 4) || !std::memcmp(fourCC, "DXT5", 4)) block = int(Block::BC3);
        else if (!std::memcmp(fourCC, "ATI1", 4) || !std::memcmp(fourCC, "BC4U", 4)) block = int(Block::BC4);
        else if (!std::memcmp(fourCC, "ATI2", 4) || !std::memcmp(fourCC, "BC5U", 4)) block = int(Block::BC5);
        else {
            error = "DDS FourCC '" + std::string(fourCC, 4) + "' is not supported";
            return false;
        }
    } else if ((pfFlags & 0x40) && bits == 32) {
        const uint32_t red = Le32(data + 92), blue = Le32(data + 100);
        if (red == 0x00ff0000 && blue == 0x000000ff) bgra = true;
        else if (!(red == 0x000000ff && blue == 0x00ff0000)) {
            error = "the DDS 32-bit channel layout is not supported";
            return false;
        }
    } else {
        error = "the DDS pixel format is not supported";
        return false;
    }

    const size_t needed = block >= 0 ? TopLevelBytes(Block(block), width, height) : size_t(width) * height * 4;
    if (size - offset < needed) {
        error = "the DDS file ends inside its top level";
        return false;
    }
    if (block >= 0) {
        DecodeBlocks(Block(block), data + offset, width, height, out);
        return true;
    }
    out.width = width;
    out.height = height;
    out.rgba.assign(data + offset, data + offset + needed);
    if (bgra) {
        for (size_t i = 0; i < needed; i += 4) std::swap(out.rgba[i], out.rgba[i + 2]);
    }
    return true;
}

} // namespace

bool DecodeImageToRgba8(const uint8_t* data, size_t size, DecodedImage& out, std::string& error)
{
    out = DecodedImage();
    if (!data || size == 0) {
        error = "no image data";
        return false;
    }
    if (size >= 2 && data[0] == 'H' && data[1] == 'x') return DecodeCrn(data, size, out, error);
    if (size >= 4 && std::memcmp(data, "DDS ", 4) == 0) return DecodeDds(data, size, out, error);
    if (size > INT32_MAX) {
        error = "the image is too large";
        return false;
    }
    int width = 0, height = 0, channels = 0;
    stbi_uc* pixels = stbi_load_from_memory(data, int(size), &width, &height, &channels, 4);
    if (!pixels) {
        error = std::string("the image could not be read: ") + stbi_failure_reason();
        return false;
    }
    out.width = uint32_t(width);
    out.height = uint32_t(height);
    out.rgba.assign(pixels, pixels + size_t(width) * height * 4);
    stbi_image_free(pixels);
    return true;
}

} // namespace Hephaestus
