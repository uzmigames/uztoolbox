#include "picture.hpp"

#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <stdexcept>
#include <string>

using Microsoft::WRL::ComPtr;

namespace catalog {
namespace {

void check(HRESULT hr, const char* what) {
    if (FAILED(hr)) throw std::runtime_error(std::string("Picture: ") + what);
}

IWICImagingFactory* factory() {   // free-threaded; every calling thread joins the multithreaded apartment first
    thread_local const HRESULT apartment = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    (void)apartment;
    static IWICImagingFactory* const shared = [] {
        CO_MTA_USAGE_COOKIE kept;                            // when the last thread of the apartment ends, Windows unloads the component under us
        check(CoIncrementMTAUsage(&kept), "no imaging component");
        ComPtr<IWICImagingFactory> made;
        check(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&made)), "no imaging component");
        return made.Detach();                                // for as long as the program runs: at its end the component may be gone already
    }();
    return shared;
}

Picture height_of(std::vector<std::uint16_t>&& four, int width, int height, int channel) {
    Picture out{width, height, std::vector<std::uint8_t>(four.size())};
    for (std::size_t i = 0; i < four.size() / 4; ++i) {
        const auto v = four[i * 4 + channel];
        for (const int at : {0, 2}) out.rgba[i * 4 + at] = static_cast<std::uint8_t>(v), out.rgba[i * 4 + at + 1] = static_cast<std::uint8_t>(v >> 8);
    }
    return out;
}

ComPtr<IWICBitmapDecoder> opened(const std::uint8_t* bytes, std::size_t size) {
    ComPtr<IWICStream> stream;
    check(factory()->CreateStream(&stream), "no stream");
    check(stream->InitializeFromMemory(const_cast<BYTE*>(bytes), static_cast<DWORD>(size)), "no stream");
    ComPtr<IWICBitmapDecoder> decoder;
    check(factory()->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder), "not a PNG or JPEG");
    return decoder;
}

Picture decode(IWICBitmapDecoder* decoder, int side, Cut cut) {
    ComPtr<IWICBitmapFrameDecode> frame;
    check(decoder->GetFrame(0, &frame), "no image in the file");
    ComPtr<IWICBitmapSource> source = frame;
    UINT width = 0, height = 0;
    check(source->GetSize(&width, &height), "no size");
    if (!width || !height || width > 16384 || height > 16384) throw std::runtime_error("Picture: size out of range");
    if (side > 0 && cut == Cut::Whole) {
        const UINT longest = std::max(width, height);
        if (longest > static_cast<UINT>(side)) {
            width = std::max(1u, width * side / longest);
            height = std::max(1u, height * side / longest);
            ComPtr<IWICBitmapScaler> scale;
            check(factory()->CreateBitmapScaler(&scale), "no scaler");
            check(scale->Initialize(source.Get(), width, height, WICBitmapInterpolationModeFant), "cannot resize");
            source = scale;
        }
    } else if (side > 0) {
        const UINT edge = std::min(width, height);
        const WICRect centre{static_cast<INT>((width - edge) / 2), static_cast<INT>((height - edge) / 2), static_cast<INT>(edge), static_cast<INT>(edge)};
        ComPtr<IWICBitmapClipper> crop;
        check(factory()->CreateBitmapClipper(&crop), "no clipper");
        check(crop->Initialize(source.Get(), &centre), "cannot crop");
        ComPtr<IWICBitmapScaler> scale;
        check(factory()->CreateBitmapScaler(&scale), "no scaler");
        check(scale->Initialize(crop.Get(), side, side, WICBitmapInterpolationModeFant), "cannot resize");
        source = scale;
        width = height = static_cast<UINT>(side);
    }
    ComPtr<IWICFormatConverter> rgba;
    check(factory()->CreateFormatConverter(&rgba), "no converter");
    check(rgba->Initialize(source.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom), "unsupported pixels");
    Picture out{static_cast<int>(width), static_cast<int>(height), std::vector<std::uint8_t>(std::size_t{width} * height * 4)};
    check(rgba->CopyPixels(nullptr, width * 4, static_cast<UINT>(out.rgba.size()), out.rgba.data()), "cannot decode");
    return out;
}

}  // namespace

Picture read_picture(const std::filesystem::path& file, int side, Cut cut) {
    ComPtr<IWICBitmapDecoder> decoder;
    check(factory()->CreateDecoderFromFilename(file.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder), "cannot open the file");
    return decode(decoder.Get(), side, cut);
}

Picture read_picture(const std::uint8_t* bytes, std::size_t size) { return decode(opened(bytes, size).Get(), 0, Cut::Whole); }

Picture read_height(const std::uint8_t* bytes, std::size_t size, int channel) {
    ComPtr<IWICBitmapFrameDecode> frame;
    check(opened(bytes, size)->GetFrame(0, &frame), "no image in the file");
    UINT width = 0, height = 0;
    check(frame->GetSize(&width, &height), "no size");
    if (!width || !height || width > 16384 || height > 16384) throw std::runtime_error("Picture: size out of range");
    ComPtr<IWICFormatConverter> wide;
    check(factory()->CreateFormatConverter(&wide), "no converter");
    check(wide->Initialize(frame.Get(), GUID_WICPixelFormat64bppRGBA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom), "unsupported pixels");
    std::vector<std::uint16_t> four(std::size_t{width} * height * 4);
    check(wide->CopyPixels(nullptr, width * 8, static_cast<UINT>(four.size() * 2), reinterpret_cast<BYTE*>(four.data())), "cannot decode");
    return height_of(std::move(four), static_cast<int>(width), static_cast<int>(height), channel);
}

void write_png(const std::filesystem::path& file, const Picture& picture, bool alpha) {
    ComPtr<IWICStream> stream;
    check(factory()->CreateStream(&stream), "no stream");
    check(stream->InitializeFromFilename(file.c_str(), GENERIC_WRITE), "cannot write the file");
    ComPtr<IWICBitmapEncoder> encoder;
    check(factory()->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder), "no PNG encoder");
    check(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache), "no PNG encoder");
    ComPtr<IWICBitmapFrameEncode> frame;
    check(encoder->CreateNewFrame(&frame, nullptr), "no frame");
    check(frame->Initialize(nullptr), "no frame");
    check(frame->SetSize(picture.width, picture.height), "no size");
    ComPtr<IWICBitmap> bitmap;
    check(factory()->CreateBitmapFromMemory(picture.width, picture.height, GUID_WICPixelFormat32bppRGBA, picture.width * 4,
                                            static_cast<UINT>(picture.rgba.size()), const_cast<BYTE*>(picture.rgba.data()), &bitmap), "no pixels");
    WICPixelFormatGUID format = alpha ? GUID_WICPixelFormat32bppBGRA : GUID_WICPixelFormat24bppBGR;
    check(frame->SetPixelFormat(&format), "no pixel format");
    ComPtr<IWICFormatConverter> bgr;
    check(factory()->CreateFormatConverter(&bgr), "no converter");
    check(bgr->Initialize(bitmap.Get(), format, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom), "no conversion");
    check(frame->WriteSource(bgr.Get(), nullptr), "cannot write");
    check(frame->Commit(), "cannot write");
    check(encoder->Commit(), "cannot write");
}

}  // namespace catalog
