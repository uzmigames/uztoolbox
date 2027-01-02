// The same pictures without the Windows Imaging Component: Wuffs reads them, and spng, which the repository already holds, writes.
#include "picture.hpp"

#include <spng.h>
#include <wuffs-v0.4.c>   // its declarations only

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>

namespace catalog {
namespace {

using Context = std::unique_ptr<spng_ctx, decltype(&spng_ctx_free)>;

void check(int error, const char* what) {
    if (error) throw std::runtime_error(std::string("Picture: ") + what);
}

struct Share { int from, count; std::vector<float> of; };   // the pixels that one smaller pixel covers, and how much of each
std::vector<Share> shares(int begin, int size, int smaller) {
    std::vector<Share> out(smaller);
    const double step = static_cast<double>(size) / smaller;
    for (int i = 0; i < smaller; ++i) {
        const double from = i * step, to = std::min<double>(size, from + step);
        const int first = static_cast<int>(from), last = std::min(size, static_cast<int>(std::ceil(to - 1e-9)));
        out[i] = {begin + first, last - first, {}};
        for (int k = first; k < last; ++k) out[i].of.push_back(static_cast<float>((std::min<double>(to, k + 1) - std::max<double>(from, k)) / (to - from)));
    }
    return out;
}

Picture reduced(const Picture& p, int x, int y, int width, int height, int to_width, int to_height) {   // the mean of what lies below each pixel
    if (width == to_width && height == to_height && !x && !y && width == p.width && height == p.height) return p;
    const auto across = shares(x, width, to_width), down = shares(y, height, to_height);
    Picture out{to_width, to_height, std::vector<std::uint8_t>(std::size_t(to_width) * to_height * 4)};
    std::vector<float> line(std::size_t(p.width) * 4);
    for (int row = 0; row < to_height; ++row) {
        std::fill(line.begin(), line.end(), 0.f);
        for (int k = 0; k < down[row].count; ++k) {
            const auto* from = p.rgba.data() + (std::size_t(down[row].from + k) * p.width + x) * 4;
            auto* sum = line.data() + std::size_t(x) * 4;
            const float share = down[row].of[k];
            for (int i = 0; i < width * 4; ++i) sum[i] += share * from[i];
        }
        auto* to = out.rgba.data() + std::size_t(row) * to_width * 4;
        for (const auto& s : across) {
            float mean[4] = {.5f, .5f, .5f, .5f};
            const float* from = line.data() + std::size_t(s.from) * 4;
            for (int k = 0; k < s.count; ++k, from += 4) for (int c = 0; c < 4; ++c) mean[c] += s.of[k] * from[c];
            for (int c = 0; c < 4; ++c) *to++ = static_cast<std::uint8_t>(std::min(255.f, mean[c]));
        }
    }
    return out;
}

struct Release { void operator()(void* p) const { std::free(p); } };

constexpr std::uint8_t kPng[] = {0x89, 'P', 'N', 'G'}, kJpeg[] = {0xff, 0xd8, 0xff};

Picture whole_picture(const std::uint8_t* bytes, std::size_t size) {
    const auto begins = [&](const auto& with) { return size >= sizeof with && !std::memcmp(bytes, with, sizeof with); };
    wuffs_base__image_decoder::unique_ptr decoder;
    if (begins(kPng)) decoder = wuffs_png__decoder::alloc_as__wuffs_base__image_decoder();
    else if (begins(kJpeg)) decoder = wuffs_jpeg__decoder::alloc_as__wuffs_base__image_decoder();
    else throw std::runtime_error("Picture: not a PNG or JPEG");
    if (!decoder) throw std::bad_alloc();
    auto from = wuffs_base__ptr_u8__reader(const_cast<std::uint8_t*>(bytes), size, true);
    wuffs_base__image_config head{};
    check(!decoder->decode_image_config(&head, &from).is_ok(), "no image in the file");
    const std::uint32_t width = head.pixcfg.width(), height = head.pixcfg.height();
    if (!width || !height || width > 16384 || height > 16384) throw std::runtime_error("Picture: size out of range");
    Picture out{static_cast<int>(width), static_cast<int>(height), std::vector<std::uint8_t>(std::size_t{width} * height * 4)};
    head.pixcfg.set(WUFFS_BASE__PIXEL_FORMAT__RGBA_NONPREMUL, WUFFS_BASE__PIXEL_SUBSAMPLING__NONE, width, height);
    wuffs_base__pixel_buffer pixels{};
    check(!pixels.set_from_slice(&head.pixcfg, wuffs_base__make_slice_u8(out.rgba.data(), out.rgba.size())).is_ok(), "unsupported pixels");
    const auto room = static_cast<std::size_t>(decoder->workbuf_len().max_incl);
    const std::unique_ptr<std::uint8_t, Release> work(static_cast<std::uint8_t*>(std::malloc(std::max<std::size_t>(room, 1))));
    if (!work) throw std::bad_alloc();
    check(!decoder->decode_frame(&pixels, &from, WUFFS_BASE__PIXEL_BLEND__SRC, wuffs_base__make_slice_u8(work.get(), room), nullptr).is_ok(), "cannot decode");
    return out;
}

Picture decode(const std::uint8_t* bytes, std::size_t size, int side, Cut cut) {
    Picture whole = whole_picture(bytes, size);
    if (side <= 0) return whole;
    if (cut == Cut::Whole) {
        const int longest = std::max(whole.width, whole.height);
        if (longest <= side) return whole;
        return reduced(whole, 0, 0, whole.width, whole.height, std::max(1, whole.width * side / longest), std::max(1, whole.height * side / longest));
    }
    const int edge = std::min(whole.width, whole.height);
    return reduced(whole, (whole.width - edge) / 2, (whole.height - edge) / 2, edge, edge, side, side);
}

}  // namespace

Picture read_picture(const std::filesystem::path& file, int side, Cut cut) {
    std::ifstream in(file, std::ios::binary | std::ios::ate);
    if (!in) throw std::runtime_error("Picture: cannot open the file");
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(std::max<std::streamoff>(0, in.tellg())));
    in.seekg(0);
    in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (!in) throw std::runtime_error("Picture: cannot open the file");
    return decode(bytes.data(), bytes.size(), side, cut);
}

Picture read_picture(const std::uint8_t* bytes, std::size_t size) { return decode(bytes, size, 0, Cut::Whole); }

// Wuffs widens no picture of 8 bits to 16, so spng reads the PNG; a JPEG has 8 bits and is widened here.
Picture read_height(const std::uint8_t* bytes, std::size_t size, int channel) {
    Picture out{};
    std::vector<std::uint16_t> four;
    if (size >= sizeof kPng && !std::memcmp(bytes, kPng, sizeof kPng)) {
        const Context ctx(spng_ctx_new(0), spng_ctx_free);
        if (!ctx) throw std::bad_alloc();
        check(spng_set_png_buffer(ctx.get(), bytes, size), "no image in the file");
        spng_ihdr head{};
        check(spng_get_ihdr(ctx.get(), &head), "no image in the file");
        if (!head.width || !head.height || head.width > 16384 || head.height > 16384) throw std::runtime_error("Picture: size out of range");
        out.width = static_cast<int>(head.width), out.height = static_cast<int>(head.height);
        four.resize(std::size_t{head.width} * head.height * 4);
        check(spng_decode_image(ctx.get(), four.data(), four.size() * 2, SPNG_FMT_RGBA16, SPNG_DECODE_TRNS), "cannot decode");
    } else {
        const Picture eight = whole_picture(bytes, size);
        out.width = eight.width, out.height = eight.height;
        four.resize(eight.rgba.size());
        for (std::size_t i = 0; i < four.size(); ++i) four[i] = static_cast<std::uint16_t>(eight.rgba[i] * 257);
    }
    out.rgba.resize(four.size());
    for (std::size_t i = 0; i < four.size() / 4; ++i)
        for (const int at : {0, 2}) std::memcpy(&out.rgba[i * 4 + at], &four[i * 4 + channel], 2);
    return out;
}

void write_png(const std::filesystem::path& file, const Picture& picture, bool alpha) {
    const std::size_t pixels = std::size_t(picture.width) * picture.height;
    std::vector<std::uint8_t> rgb(alpha ? 0 : pixels * 3);
    for (std::size_t i = 0; i < pixels && !alpha; ++i) std::memcpy(&rgb[i * 3], &picture.rgba[i * 4], 3);
    const std::vector<std::uint8_t>& written = alpha ? picture.rgba : rgb;
    const std::unique_ptr<std::FILE, int (*)(std::FILE*)> out(std::fopen(file.c_str(), "wb"), std::fclose);
    if (!out) throw std::runtime_error("Picture: cannot write the file");
    const Context ctx(spng_ctx_new(SPNG_CTX_ENCODER), spng_ctx_free);
    if (!ctx) throw std::bad_alloc();
    spng_ihdr head{};
    head.width = static_cast<std::uint32_t>(picture.width);
    head.height = static_cast<std::uint32_t>(picture.height);
    head.bit_depth = 8;
    head.color_type = alpha ? SPNG_COLOR_TYPE_TRUECOLOR_ALPHA : SPNG_COLOR_TYPE_TRUECOLOR;
    check(spng_set_png_file(ctx.get(), out.get()), "cannot write");
    check(spng_set_ihdr(ctx.get(), &head), "no size");
    check(spng_encode_image(ctx.get(), written.data(), written.size(), SPNG_FMT_PNG, SPNG_ENCODE_FINALIZE), "cannot write");
    if (std::fflush(out.get())) throw std::runtime_error("Picture: cannot write");
}

}  // namespace catalog
