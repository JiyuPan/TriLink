#include "NativeVideo.h"
#include <windows.h>
#include <winternl.h>
#include <wrl/client.h>
#include <wincodec.h>
#include <d3d11.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mferror.h>
#include <mftransform.h>
#include <codecapi.h>
#include <wmcodecdsp.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <utility>

#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")
#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "wmcodecdspuuid.lib")
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "delayimp.lib")

namespace {
using Microsoft::WRL::ComPtr;
using Bytes = std::vector<uint8_t>;
constexpr size_t MaxPacket = 3 * 1024 * 1024;

void check(HRESULT hr) { if (FAILED(hr)) throw hr; }
void require(bool ok) { if (!ok) throw E_INVALIDARG; }

// A borrowed NV12 image. Y and interleaved UV can have padding at row and plane ends.
struct Image {
    const BYTE *y, *uv;
    int w, h, pitch;
};

// Cache the portrait resampling coordinates. Process a narrow tile of source rows at
// a time so the rotated image is written in contiguous spans, including packed UV.
struct Rotation {
    std::vector<int> column, row;
    void prepare(int w, int h, int margin) {
        column.resize(h);
        row.resize(w-2*margin);
        for (int y=0; y<h; ++y) column[y]=(y*w+w/2)/h;
        for (int x=0; x<int(row.size()); ++x) row[x]=(x*h+h/2)/int(row.size());
    }
};

template<class Pixel>
void rotatePlane(Pixel* dest, const BYTE* src, int w, int h, int pitch, int margin, int turns,
                 const Rotation& map, bool clear, bool mirror) {
    if (!turns && !mirror) {
        size_t bytes = w * sizeof(Pixel);
        if (bytes == pitch) memcpy(dest, src, bytes * h);
        else for (int y = 0; y < h; ++y) memcpy(dest + y*w, src + y*pitch, bytes);
    } else if (!(turns&1)) {
        // Mirror horizontal display coordinates, keeping interleaved UV pairs intact.
        bool reverse=(turns==2)!=mirror;
        for (int y = 0; y < h; ++y) {
            auto line = reinterpret_cast<const Pixel*>(src + (turns==2?h-1-y:y)*pitch);
            if (reverse) std::reverse_copy(line, line+w, dest + y*w);
            else memcpy(dest+y*w,line,w*sizeof(Pixel));
        }
    } else {
        // Walk one source row at a time. Portrait fits inside the agreed landscape frame.
        if (clear) std::fill_n(dest, w*h, Pixel(sizeof(Pixel) == 1 ? 16 : 0x8080));
        constexpr int Tile=16;
        const Pixel* lines[Tile];
        for (int x = 0; x < int(map.row.size()); x+=Tile) {
            int count=std::min(Tile,int(map.row.size())-x);
            for (int i=0;i<count;++i) {
                int sy=map.row[mirror?int(map.row.size())-1-x-i:x+i];
                lines[i]=reinterpret_cast<const Pixel*>(src + (turns==1 ? h-1-sy : sy)*pitch);
            }
            for (int y=0;y<h;++y) {
                auto out=dest+(turns==1 ? y : h-1-y)*w+margin+x;
                int sx=map.column[y];
                for(int i=0;i<count;++i) out[i]=lines[i][sx];
            }
        }
    }
}

// Wire layout of obsproject/obs-studio plugins/win-dshow/shared-memory-queue.c.
// Offsets and dimensions are never read back from this externally writable mapping.
struct ObsQueue {
    struct Header {
        volatile LONG writer, reader, state;
        DWORD offsets[3], type, width, height;
        uint64_t interval;
        DWORD reserved[8];
    };
    static_assert(sizeof(Header)==80 && offsetof(Header, interval)==40);
    HANDLE file = nullptr;
    Header* view = nullptr;
    DWORD slotBytes = 0, sequence = 0;
    Rotation yMap,uvMap;
    bool portrait[3]{};
    int width=0,height=0,margin=0;
    ULONGLONG queryAfter=0, keepUntil=0;
    bool reading=false;

    // OBS keeps its read handle for the lifetime of the capture filter. Query only
    // our section object, never the system handle table. Fail open for compatibility.
    bool hasReader() {
        if (!view) return false;
        ULONGLONG now=GetTickCount64();
        if (now<queryAfter) return reading;
        queryAfter=now+250;
        static auto query=reinterpret_cast<decltype(&NtQueryObject)>(
            GetProcAddress(GetModuleHandleW(L"ntdll.dll"),"NtQueryObject"));
        PUBLIC_OBJECT_BASIC_INFORMATION info{};
        ULONG size=0;
        if (!query || query(file,ObjectBasicInformation,&info,sizeof info,&size)<0 ||
                size<offsetof(PUBLIC_OBJECT_BASIC_INFORMATION,PointerCount) || !info.HandleCount) {
            queryAfter=~0ULL;
            return reading=true;
        }
        if (info.HandleCount>1) keepUntil=now+1200;
        return reading=now<keepUntil;
    }
    void blank() {
        // READY advertises the agreed dimensions even before the first client starts.
        BYTE* slot=reinterpret_cast<BYTE*>(view)+96+(sequence%3)*slotBytes;
        memset(slot,0,32);
        memset(slot+32,16,width*height);
        memset(slot+32+width*height,128,width*height/2);
        InterlockedExchange(&view->state,2);
    }
    ~ObsQueue() { close(); }
    void close() {
        reading=false;
        if (view) {
            InterlockedExchange(&view->state, 3);
            UnmapViewOfFile(view);
            view = nullptr;
        }
        if (file) CloseHandle(file);
        file = nullptr;
    }
    bool open(int w, int h, int fps, bool* occupied=nullptr) {
        slotBytes = (w*h*3/2 + 32 + 31) & ~31u;
        DWORD bytes = 96 + 3*slotBytes;
        file = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, bytes, L"OBSVirtualCamVideo");
        if (!file) return false;
        if (GetLastError()==ERROR_ALREADY_EXISTS) {
            // An old reader or another producer owns it. Never map the existing section.
            close();
            if (occupied) *occupied=true;
            return false;
        }
        view = static_cast<Header*>(MapViewOfFile(file, FILE_MAP_WRITE, 0, 0, bytes));
        if (!view) { close(); return false; }
        sequence = 0;
        width=w; height=h; margin=((w - h*h/w + 2)/4)*2;
        reading=false; queryAfter=keepUntil=0;
        std::fill_n(portrait,3,false);
        try {
            yMap.prepare(w,h,margin);
            uvMap.prepare(w/2,h/2,margin/2);
        } catch (const std::bad_alloc&) { close(); return false; }
        for (DWORD i = 0; i < 3; ++i) view->offsets[i] = 96 + i*slotBytes;
        view->width = w;
        view->height = h;
        view->interval = 10000000 / fps;
        InterlockedExchange(&view->state, 1);
        blank();
        return true;
    }
    void send(const Image& in, int turns, bool mirror=false) {
        ++sequence;
        InterlockedExchange(&view->writer, LONG(sequence));
        BYTE* dst = reinterpret_cast<BYTE*>(view) + 96 + (sequence%3)*slotBytes;
        LARGE_INTEGER now{}, frequency{};
        QueryPerformanceCounter(&now);
        QueryPerformanceFrequency(&frequency);
        *reinterpret_cast<uint64_t*>(dst) = uint64_t(now.QuadPart*(1e9/frequency.QuadPart));
        dst += 32;
        int w=in.w, h=in.h;
        bool clear=!portrait[sequence%3];
        portrait[sequence%3]=(turns&1)!=0;
        rotatePlane(dst, in.y, w, h, in.pitch, margin, turns,yMap,clear,mirror);
        rotatePlane(reinterpret_cast<uint16_t*>(dst+w*h), in.uv, w/2, h/2, in.pitch, margin/2, turns,uvMap,clear,mirror);
        InterlockedExchange(&view->reader, LONG(sequence));
        InterlockedExchange(&view->state, 2);
    }
};

BYTE clip(int n) { return BYTE(std::clamp(n, 0, 255)); }

// WIC is initialized only for JPEG fallback or a visible preview.
class Jpeg {
    ComPtr<IWICImagingFactory> factory;
    Bytes rgb, nv12, planes;
    bool planarEncode=true;
    void init() {
        if (!factory) check(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                            IID_PPV_ARGS(&factory)));
    }
public:
    Image read(Bytes& data, int w, int h, bool thumbnailOnly) {
        init();
        ComPtr<IWICBitmapDecoder> dec;
        ComPtr<IWICStream> stream;
        check(factory->CreateStream(&stream));
        check(stream->InitializeFromMemory(data.data(), DWORD(data.size())));
        check(factory->CreateDecoder(GUID_ContainerFormatJpeg, &GUID_VendorMicrosoft, &dec));
        check(dec->Initialize(stream.Get(), WICDecodeMetadataCacheOnDemand));
        ComPtr<IWICBitmapFrameDecode> frame;
        check(dec->GetFrame(0, &frame));
        UINT width, height;
        check(frame->GetSize(&width, &height));
        require(width==UINT(w) && height==UINT(h));
        ComPtr<IWICBitmapScaler> scaler;
        IWICBitmapSource* source = frame.Get();
        if (thumbnailOnly && w>544) {
            w = 544; h = 306;
            check(factory->CreateBitmapScaler(&scaler));
            check(scaler->Initialize(source,w,h,WICBitmapInterpolationModeLinear));
            source = scaler.Get();
        }
        ComPtr<IWICFormatConverter> converter;
        check(factory->CreateFormatConverter(&converter));
        check(converter->Initialize(source, GUID_WICPixelFormat24bppBGR, WICBitmapDitherTypeNone, nullptr,
                                    0, WICBitmapPaletteTypeCustom));
        rgb.resize(w*h*3);
        check(converter->CopyPixels(nullptr, 3*w, UINT(rgb.size()), rgb.data()));
        nv12.resize(w*h*3/2);
        BYTE* uv = nv12.data()+w*h;
        for (int y=0; y<h; y+=2) for (int x=0; x<w; x+=2) {
            int r=0,g=0,b=0;
            for (int i : {0,1,w,w+1}) {
                int pos=y*w+x+i;
                const BYTE* p=rgb.data()+pos*3;
                nv12[pos] = BYTE(16+((66*p[2]+129*p[1]+25*p[0]+128)>>8));
                r+=p[2]; g+=p[1]; b+=p[0];
            }
            uv[(y/2)*w+x]   = BYTE(128+((-38*r-74*g+112*b+512)>>10));
            uv[(y/2)*w+x+1] = BYTE(128+((112*r-94*g-18*b+512)>>10));
        }
        return {nv12.data(),uv,w,h,w};
    }

    // JPEG and the decoder both use 4:2:0. Sample directly into JPEG's full-range
    // planes rather than converting each pixel to RGB and then back to YCbCr.
    bool writePlanar(IWICBitmapFrameEncode* frame,const Image& in,int turns,int w,int h,bool mirror=false) {
        ComPtr<IWICPlanarBitmapFrameEncode> target;
        if (FAILED(frame->QueryInterface(IID_PPV_ARGS(&target)))) return false;
        static const auto lut=[] {
            std::array<std::array<BYTE,256>,2> table{};
            for(int i=0;i<256;++i) {
                table[0][i]=clip(((i-16)*255+109)/219);
                table[1][i]=clip(((i-16)*255+112)/224);
            }
            return table;
        }();
        planes.resize(w*h*3/2);
        for(int chroma:{0,1}) {
            const auto& convert=lut[chroma];
            const BYTE* src=chroma?in.uv:in.y;
            BYTE* dst=planes.data()+(chroma?w*h:0);
            int stride=w>>chroma, width=544>>chroma, height=306>>chroma;
            int srcWidth=in.w>>chroma,srcHeight=in.h>>chroma;
            int dx=turns==1?stride:turns==2?-1:turns==3?-stride:1;
            if (mirror && !(turns&1)) dx=-dx;
            int column[544];
            for(int x=0;x<width;++x) column[x]=((x*srcWidth+srcWidth/2)/width)<<chroma;
            for(int y=0;y<height;++y) {
                const auto row=src+((y*srcHeight+srcHeight/2)/height)*in.pitch;
                int pos=turns==1 ? height-1-y : turns==2 ? (height-y)*width-1 :
                        turns==3 ? (width-1)*stride+y : y*width;
                if (mirror) pos+=stride-1-2*(pos%stride);
                if (!chroma) {
                    for(int x=0;x<width;++x,pos+=dx) dst[pos]=convert[row[column[x]]];
                } else {
                    for(int x=0;x<width;++x,pos+=dx) {
                        int sx=column[x];
                        dst[2*pos]=convert[row[sx]];
                        dst[2*pos+1]=convert[row[sx+1]];
                    }
                }
            }
        }
        WICBitmapPlane output[]={
            {GUID_WICPixelFormat8bppY,planes.data(),UINT(w),UINT(w*h)},
            {GUID_WICPixelFormat16bppCbCr,planes.data()+w*h,UINT(w),UINT(w*h/2)}
        };
        return SUCCEEDED(target->WritePixels(h,output,2));
    }

    void convertBgr(const Image& in,int turns,bool mirror) {
        int w = turns&1 ? 306 : 544, h = turns&1 ? 544 : 306;
        rgb.resize(w*h*3);
        for (int y=0; y<306; ++y) {
            int sy = (y*in.h + in.h/2)/306;
            const BYTE* luma = in.y+sy*in.pitch;
            const BYTE* uv = in.uv+(sy/2)*in.pitch;
            for (int x=0; x<544; ++x) {
                int sx = (x*in.w + in.w/2)/544;
                int level = 298*(luma[sx]-16)+128;
                int u=uv[sx&~1]-128, v=uv[sx|1]-128;
                int pos = turns==1 ? x*w+305-y : turns==2 ? (305-y)*w+543-x :
                          turns==3 ? (543-x)*w+y : y*w+x;
                if (mirror) pos+=w-1-2*(pos%w);
                BYTE* pixel = rgb.data()+pos*3;
                pixel[0]=clip((level+516*u)>>8);
                pixel[1]=clip((level-100*u-208*v)>>8);
                pixel[2]=clip((level+409*v)>>8);
            }
        }
    }

    Bytes thumbnail(const Image& in, int turns, bool mirror=false) {
        init();
        int w = turns&1 ? 306 : 544, h = turns&1 ? 544 : 306;
        ComPtr<IStream> stream;
        check(CreateStreamOnHGlobal(nullptr, TRUE, &stream));
        ComPtr<IWICBitmapEncoder> enc;
        check(factory->CreateEncoder(GUID_ContainerFormatJpeg, &GUID_VendorMicrosoft, &enc));
        check(enc->Initialize(stream.Get(), WICBitmapEncoderNoCache));
        ComPtr<IWICBitmapFrameEncode> frame;
        ComPtr<IPropertyBag2> opts;
        check(enc->CreateNewFrame(&frame, &opts));
        PROPBAG2 prop{};
        prop.pstrName = const_cast<LPOLESTR>(L"ImageQuality");
        VARIANT quality{};
        quality.vt=VT_R4; quality.fltVal=0.8f;
        check(opts->Write(1, &prop, &quality));
        check(frame->Initialize(opts.Get()));
        check(frame->SetSize(w,h));
        auto fmt=GUID_WICPixelFormat24bppBGR;
        check(frame->SetPixelFormat(&fmt));
        require(fmt==GUID_WICPixelFormat24bppBGR);
        if (planarEncode) {
            if (!writePlanar(frame.Get(),in,turns,w,h,mirror)) {
                planarEncode=false;
                return thumbnail(in,turns,mirror);
            }
        } else {
            convertBgr(in,turns,mirror);
            check(frame->WritePixels(h, w*3, UINT(rgb.size()), rgb.data()));
        }
        check(frame->Commit());
        check(enc->Commit());
        STATSTG st{};
        check(stream->Stat(&st, STATFLAG_NONAME));
        require(st.cbSize.QuadPart > 0 && st.cbSize.QuadPart <= MaxPacket);
        Bytes result(st.cbSize.LowPart);
        check(stream->Seek({}, STREAM_SEEK_SET, nullptr));
        ULONG got=0;
        check(stream->Read(result.data(), ULONG(result.size()), &got));
        require(got==result.size());
        return result;
    }
};

struct BufferLock {
    IMFMediaBuffer* buffer;
    DWORD length = 0;
    BYTE* data = nullptr;
    explicit BufferLock(IMFMediaBuffer* b) : buffer(b) { check(b->Lock(&data, nullptr, &length)); }
    ~BufferLock() { buffer->Unlock(); }
};

struct MediaPlatform {
    bool active = false;
    void init() {
        if (!active) {
            HMODULE module = LoadLibraryExW(L"mfplat.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
            if (!module) throw E_NOTIMPL;
            HRESULT hr = MFStartup(MF_VERSION, MFSTARTUP_LITE);
            FreeLibrary(module);
            check(hr);
            active = true;
        }
    }
    ~MediaPlatform() { if (active) MFShutdown(); }
};

struct Graphics {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IMFDXGIDeviceManager> manager;
    ComPtr<ID3D11Texture2D> staging;
    UINT pitchWidth = 0, pitchHeight = 0;

    void attach(IMFTransform* decoder) {
        ComPtr<IMFAttributes> attrs;
        check(decoder->GetAttributes(&attrs));
        require(MFGetAttributeUINT32(attrs.Get(), MF_SA_D3D11_AWARE, FALSE)!=FALSE);
        check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
            D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
            &device, nullptr, &context));
        ComPtr<ID3D10Multithread> sync;
        check(context.As(&sync));
        sync->SetMultithreadProtected(TRUE);
        UINT reset;
        check(MFCreateDXGIDeviceManager(&reset, &manager));
        check(manager->ResetDevice(device.Get(), reset));
        check(decoder->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, ULONG_PTR(manager.Get())));
    }

    template<class Emit>
    void read(IMFDXGIBuffer* buffer, int w, int h, Emit& emit) {
        ComPtr<ID3D11Texture2D> source;
        check(buffer->GetResource(IID_PPV_ARGS(&source)));
        D3D11_TEXTURE2D_DESC desc{};
        source->GetDesc(&desc);
        require(device && desc.Format==DXGI_FORMAT_NV12 && desc.Width>=UINT(w) && desc.Width<=UINT(w+128)
            && desc.Height>=UINT(h) && desc.Height<=UINT(h+128) && desc.SampleDesc.Count==1);
        if (!staging || pitchWidth!=desc.Width || pitchHeight!=desc.Height) {
            staging.Reset();
            pitchWidth = desc.Width; pitchHeight = desc.Height;
            desc.ArraySize=desc.MipLevels=1;
            desc.BindFlags=desc.MiscFlags=0;
            desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
            desc.Usage=D3D11_USAGE_STAGING;
            check(device->CreateTexture2D(&desc, nullptr, &staging));
        }
        UINT index=0;
        check(buffer->GetSubresourceIndex(&index));
        context->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, source.Get(), index, nullptr);
        D3D11_MAPPED_SUBRESOURCE surface{};
        check(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &surface));
        auto pixels = static_cast<BYTE*>(surface.pData);
        try {
            require(pixels && surface.RowPitch>=UINT(w) && surface.RowPitch<=16384);
            emit(Image{pixels,pixels+surface.RowPitch*pitchHeight,w,h,int(surface.RowPitch)});
        } catch (...) { context->Unmap(staging.Get(),0); throw; }
        context->Unmap(staging.Get(),0);
    }
};

class Decoder {
    Graphics graphics;
    ComPtr<IMFTransform> mft;
    ComPtr<IMFSample> reuse;
    int w, h, pitch=0, rows=0;
    LONGLONG stamp=0, interval;
    std::deque<std::pair<LONGLONG,int>> rotations;

    void selectOutput() {
        reuse.Reset();
        for (DWORD i=0; i<32; ++i) {
            ComPtr<IMFMediaType> type;
            check(mft->GetOutputAvailableType(0, i, &type));
            GUID subtype{};
            check(type->GetGUID(MF_MT_SUBTYPE, &subtype));
            if (subtype != MFVideoFormat_NV12) continue;
            UINT32 width=0, height=0;
            check(MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &width, &height));
            require(width>=UINT(w) && width<=UINT(w+32) && height>=UINT(h) && height<=UINT(h+32));
            // H.264 stores complete macroblocks. E.g. 1088 rows with a 1080-row aperture.
            bool exact = width==UINT(w) && height==UINT(h);
            for (auto key : {MF_MT_MINIMUM_DISPLAY_APERTURE, MF_MT_GEOMETRIC_APERTURE}) {
                MFVideoArea area{};
                if (SUCCEEDED(type->GetBlob(key,reinterpret_cast<BYTE*>(&area),sizeof(area),nullptr))) {
                    require(!area.OffsetX.value && !area.OffsetY.value &&
                            area.Area.cx==w && area.Area.cy==h);
                    exact=true;
                }
            }
            require(exact);
            pitch = int(MFGetAttributeUINT32(type.Get(), MF_MT_DEFAULT_STRIDE, width));
            rows = int(height);
            require(pitch>=w && pitch<=w+1024 && !(pitch&1));
            check(mft->SetOutputType(0,type.Get(),0));
            MFT_OUTPUT_STREAM_INFO stream{};
            check(mft->GetOutputStreamInfo(0,&stream));
            if (!(stream.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES|MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES))) {
                ComPtr<IMFMediaBuffer> memory;
                DWORD bytes=std::max(stream.cbSize, DWORD(pitch*rows*3/2));
                require(bytes<=32*1024*1024 && stream.cbAlignment<=4096);
                check(MFCreateAlignedMemoryBuffer(bytes,MF_16_BYTE_ALIGNMENT,&memory));
                check(MFCreateSample(&reuse));
                check(reuse->AddBuffer(memory.Get()));
            }
            return;
        }
        throw MF_E_INVALIDMEDIATYPE;
    }

    template<class Emit>
    void output(Emit& emit, bool deliver) {
        for (int i=0; i<16; ++i) {
            MFT_OUTPUT_DATA_BUFFER out{};
            if (reuse) {
                // Software transforms expect an empty destination on every call.
                ComPtr<IMFMediaBuffer> buffer;
                check(reuse->GetBufferByIndex(0,&buffer));
                check(buffer->SetCurrentLength(0));
                check(reuse->DeleteAllItems());
            }
            out.pSample = reuse.Get();
            DWORD status=0;
            HRESULT hr = mft->ProcessOutput(0,1,&out,&status);
            if (out.pEvents) out.pEvents->Release();
            ComPtr<IMFSample> own;
            if (out.pSample && out.pSample!=reuse.Get()) own.Attach(out.pSample);
            if (hr==MF_E_TRANSFORM_NEED_MORE_INPUT) return;
            if (hr==MF_E_TRANSFORM_STREAM_CHANGE) { selectOutput(); continue; }
            check(hr);
            require(out.pSample!=nullptr && !rotations.empty());
            LONGLONG time=0;
            auto rotation = rotations.begin();
            if (SUCCEEDED(out.pSample->GetSampleTime(&time))) {
                auto it=std::find_if(rotations.begin(),rotations.end(),
                    [time](const auto& pair) { return pair.first==time; });
                if (it!=rotations.end()) rotation=it;
            }
            int turns=rotation->second;
            rotations.erase(rotation);
            if (!deliver) continue; // Preserve H.264 references without GPU readback.
            ComPtr<IMFMediaBuffer> memory;
            check(out.pSample->ConvertToContiguousBuffer(&memory));
            ComPtr<IMFDXGIBuffer> dxgi;
            if (SUCCEEDED(memory.As(&dxgi))) {
                auto present = [&](const Image& frame){ emit(frame,turns); };
                graphics.read(dxgi.Get(),w,h,present);
            } else {
                BufferLock lock(memory.Get());
                require(lock.length>=size_t(pitch*rows*3/2));
                emit(Image{lock.data,lock.data+pitch*rows,w,h,pitch},turns);
            }
        }
        throw E_FAIL;
    }

public:
    Decoder(int kind, int width, int height, int fps, bool hardware)
        : w(width), h(height), interval(10000000/fps) {
        if (kind==2) {
            check(CoCreateInstance(CLSID_CMSH264DecoderMFT,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&mft)));
        } else {
            IMFActivate** list=nullptr;
            UINT32 count=0;
            MFT_REGISTER_TYPE_INFO input{MFMediaType_Video,MFVideoFormat_VP80};
            MFT_REGISTER_TYPE_INFO output{MFMediaType_Video,MFVideoFormat_NV12};
            check(MFTEnumEx(MFT_CATEGORY_VIDEO_DECODER,MFT_ENUM_FLAG_SYNCMFT|MFT_ENUM_FLAG_SORTANDFILTER,
                            &input,&output,&list,&count));
            for (UINT32 i=0;i<count;++i) {
                if (!mft) list[i]->ActivateObject(IID_PPV_ARGS(&mft));
                list[i]->Release();
            }
            CoTaskMemFree(list);
            if (!mft) throw MF_E_TOPO_CODEC_NOT_FOUND;
        }
        ComPtr<IMFAttributes> attrs;
        if (SUCCEEDED(mft->GetAttributes(&attrs))) attrs->SetUINT32(MF_LOW_LATENCY,TRUE);
        ComPtr<ICodecAPI> controls;
        if (SUCCEEDED(mft.As(&controls))) {
            VARIANT option{};
            option.vt=VT_BOOL; option.boolVal=VARIANT_TRUE;
            controls->SetValue(&CODECAPI_AVLowLatencyMode,&option);
            option.vt=VT_UI4; option.ulVal=2;
            controls->SetValue(&CODECAPI_AVDecNumWorkerThreads,&option);
        }
        if (hardware) graphics.attach(mft.Get());
        ComPtr<IMFMediaType> type;
        check(MFCreateMediaType(&type));
        check(type->SetGUID(MF_MT_MAJOR_TYPE,MFMediaType_Video));
        check(type->SetGUID(MF_MT_SUBTYPE,kind==2 ? MFVideoFormat_H264 : MFVideoFormat_VP80));
        check(type->SetUINT32(MF_MT_INTERLACE_MODE,MFVideoInterlace_Progressive));
        check(MFSetAttributeSize(type.Get(),MF_MT_FRAME_SIZE,w,h));
        check(MFSetAttributeRatio(type.Get(),MF_MT_FRAME_RATE,fps,1));
        check(MFSetAttributeRatio(type.Get(),MF_MT_PIXEL_ASPECT_RATIO,1,1));
        check(mft->SetInputType(0,type.Get(),0));
        selectOutput();
        check(mft->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING,0));
        check(mft->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM,0));
    }
    ~Decoder() {
        mft->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH,0);
        mft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING,0);
        if (graphics.manager) mft->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER,0);
    }

    bool discontinuity() {
        rotations.clear();
        stamp=0;
        return SUCCEEDED(mft->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH,0)) &&
               SUCCEEDED(mft->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM,0));
    }

    template<class Emit>
    void feed(const Bytes& bytes,bool key,int turns,Emit emit,bool deliver=true) {
        ComPtr<IMFSample> sample;
        ComPtr<IMFMediaBuffer> buffer;
        check(MFCreateMemoryBuffer(DWORD(bytes.size()),&buffer));
        {
            BufferLock lock(buffer.Get());
            memcpy(lock.data,bytes.data(),bytes.size());
        }
        check(buffer->SetCurrentLength(DWORD(bytes.size())));
        check(MFCreateSample(&sample));
        check(sample->AddBuffer(buffer.Get()));
        check(sample->SetSampleTime(stamp));
        check(sample->SetSampleDuration(interval));
        if (key) check(sample->SetUINT32(MFSampleExtension_CleanPoint,TRUE));
        if (stamp==0) check(sample->SetUINT32(MFSampleExtension_Discontinuity,TRUE));
        HRESULT hr=mft->ProcessInput(0,sample.Get(),0);
        if (hr==MF_E_NOTACCEPTING) {
            output(emit,deliver);
            hr=mft->ProcessInput(0,sample.Get(),0);
        }
        check(hr);
        require(rotations.size()<16);
        rotations.emplace_back(stamp,turns);
        stamp+=interval;
        output(emit,deliver);
    }
};
} // namespace

struct NativeVideo::Impl {
    PreviewSink notifyPreview;
    struct Packet {
        int kind, turns;
        bool key;
        Bytes bytes;
    };
    std::mutex lifecycle, lock;
    std::condition_variable wake;
    std::thread worker;
    std::deque<Packet> queue;
    ObsQueue sink;
    int width=0, height=0, fps=0, inputKind=0, previewFps=12;
    bool mirrored=false;
    bool running=false, show=false, resync=true, reset=false, release=false, clearOutput=false;
    uint64_t received=0, dropped=0, failed=0, epoch=0;
    ULONGLONG previewTime=0, retryOutputAt=0;
    using Clock = std::chrono::steady_clock;
    Clock::time_point nextPreview{};
    Bytes image;
    std::wstring base, state=L"摄像头已关闭";

    void openOutputLocked() {
        // Called at start or from an existing demand check. A failed open never
        // publishes a view, so the worker cannot be sending into a retry target.
        bool occupied=false, retry=retryOutputAt!=0, normal=state==base;
        retryOutputAt=0;
        if (!NativeVideo::obs()) base=L"未检测到 OBS 虚拟摄像头 · 仅预览";
        else if (sink.open(width,height,fps,&occupied)) base=L"OBS 虚拟摄像头 · NV12";
        else if (occupied) {
            base=L"OBS 虚拟摄像头被占用 · 仅预览";
            retryOutputAt=GetTickCount64()+(retry?3000:1000);
        } else base=L"OBS 虚拟摄像头不可用 · 仅预览";
        if (normal) state=base;
    }

    int demandLocked() {
        if (!running) return 0;
        if (retryOutputAt && GetTickCount64()>=retryOutputAt) openOutputLocked();
        bool wasReading=sink.reading;
        if (sink.hasReader()) return fps;
        if (wasReading) {
            clearOutput=true;
            if (!show) flushLocked();
            wake.notify_one();
        }
        return show ? std::min(previewFps,fps) : 0;
    }
    bool previewDue(Clock::time_point now,bool stream) const {
        // At the negotiated rate the camera is already the frame clock. Comparing
        // successive arrival times to a full period would lose jittered frames.
        if (!show || previewFps>=fps) return show;
        auto tolerance=std::chrono::microseconds(stream?10000:440000/previewFps);
        return now+tolerance>=nextPreview;
    }
    void flushLocked(bool discardDecoder=true) {
        dropped+=queue.size();
        queue.clear();
        resync=true;
        ++epoch;
        reset=true;
        release=release || discardDecoder;
        wake.notify_one();
    }
    void shutdown() {
        {
            std::lock_guard guard(lock);
            running=false;
            show=false;
            retryOutputAt=0;
            flushLocked();
        }
        if (worker.joinable()) worker.join();
        std::lock_guard guard(lock);
        sink.close();
        Bytes().swap(image);
        state=L"摄像头已关闭";
    }

    void work() {
        MediaPlatform platform;
        std::unique_ptr<Decoder> decoder;
        Jpeg jpeg;
        bool tryGpu=true;
        for (;;) {
            Packet packet;
            uint64_t serial;
            bool stream, wantPreview;
            {
                std::unique_lock guard(lock);
                wake.wait(guard,[&]{return !running || !queue.empty() || reset || clearOutput;});
                if (!running) break;
                if (clearOutput) {
                    clearOutput=false;
                    guard.unlock();
                    sink.blank();
                    continue;
                }
                if (reset) {
                    bool discard=release;
                    release=reset=false;
                    guard.unlock();
                    // A short backlog needs a key frame, not another D3D device initialization.
                    if (discard || (decoder && !decoder->discontinuity())) decoder.reset();
                    if (discard) jpeg=Jpeg{};
                    continue;
                }
                packet=std::move(queue.front());
                queue.pop_front();
                serial=epoch;
                stream=sink.reading;
                wantPreview=previewDue(Clock::now(),stream);
            }

            auto emit = [&](const Image& frame,int turns) {
                bool makePreview, flip;
                {
                    std::lock_guard guard(lock);
                    if (serial!=epoch) return;
                    ++received;
                    auto now=Clock::now();
                    flip=mirrored;
                    makePreview=previewDue(now,stream);
                    if (makePreview && previewFps<fps) {
                        auto period=std::chrono::microseconds(1000000/previewFps);
                        if (now>nextPreview+period) nextPreview=now;
                        nextPreview+=period;
                    }
                    if (state!=base) state=base;
                }
                if (stream) sink.send(frame,turns,flip);
                if (makePreview) {
                    try {
                        Bytes thumbnail=jpeg.thumbnail(frame,turns,flip);
                        {
                            std::lock_guard guard(lock);
                            if (!show || serial!=epoch || flip!=mirrored) return;
                            previewTime=GetTickCount64();
                            if (!notifyPreview) image=std::move(thumbnail);
                        }
                        // Notify after releasing the decoder lock, without waiting for the next input packet.
                        if (notifyPreview) notifyPreview(std::move(thumbnail));
                    } catch (...) {
                        std::lock_guard guard(lock);
                        ++failed;
                        state=L"生成预览失败";
                    }
                }
            };
            try {
                if (packet.kind==1) {
                    if (!stream && !wantPreview) continue;
                    emit(jpeg.read(packet.bytes,width,height,!stream),packet.turns);
                } else {
                    platform.init();
                    auto decode = [&](bool gpu) {
                        if (!decoder) decoder=std::make_unique<Decoder>(packet.kind,width,height,fps,gpu);
                        decoder->feed(packet.bytes,packet.key,packet.turns,emit,stream||wantPreview);
                    };
                    if (tryGpu && packet.kind==2) {
                        try { decode(true); }
                        catch (...) {
                            decoder.reset();
                            tryGpu=false;
                            if (!packet.key) throw;
                            decode(false);
                        }
                    } else decode(false);
                }
            } catch (...) {
                std::lock_guard guard(lock);
                if (serial!=epoch) continue;
                ++failed;
                flushLocked();
                state=packet.kind==3 ? L"VP8 解码不可用，请切换到 JPEG 兼容模式" :
                      packet.kind==2 ? L"H.264 解码失败，正在等待关键帧" : L"JPEG 帧无效或尺寸不匹配";
            }
        }
    }
    void run() noexcept {
        HRESULT hr=CoInitializeEx(nullptr,COINIT_MULTITHREADED);
        try {
            check(hr);
            work();
        } catch (...) {
            std::lock_guard guard(lock);
            ++failed;
            running=false;
            state=L"视频线程不可用，请重新连接";
        }
        if (SUCCEEDED(hr)) CoUninitialize();
    }
};

bool NativeVideo::obs() {
    wchar_t path[1024]{};
    DWORD size=sizeof(path);
    if (RegGetValueW(HKEY_CLASSES_ROOT,
             L"CLSID\\{A3FCE0F5-3493-419F-958A-ABA1250EC20B}\\InprocServer32",nullptr,
             RRF_RT_REG_SZ|RRF_RT_REG_EXPAND_SZ,nullptr,path,&size)!=ERROR_SUCCESS) return false;
    // A virtual-camera registration must point at a local DLL. Do not probe UNC shares.
    if(!path[0]||path[1]!=L':'||(path[2]!=L'\\'&&path[2]!=L'/'))return false;
    wchar_t drive[]={path[0],L':',L'\\',0};
    if(GetDriveTypeW(drive)!=DRIVE_FIXED)return false;
    DWORD attrs=GetFileAttributesW(path);
    return attrs!=INVALID_FILE_ATTRIBUTES && !(attrs&FILE_ATTRIBUTE_DIRECTORY);
}
NativeVideo::NativeVideo(PreviewSink sink) : p(std::make_unique<Impl>()) { p->notifyPreview=std::move(sink); }
NativeVideo::~NativeVideo() { stop(); }

void NativeVideo::start(int width,int height,int fps) {
    std::lock_guard lifecycle(p->lifecycle);
    p->shutdown();
    std::lock_guard guard(p->lock);
    p->received=p->dropped=p->failed=0;
    if (width<16 || width>4096 || height<16 || height>2160 || height>width ||
        (width&1) || (height&1) || fps<1 || fps>60) {
        p->state=L"视频尺寸或帧率无效";
        return;
    }
    p->width=width; p->height=height; p->fps=fps;
    p->inputKind=0;
    p->clearOutput=false;
    p->nextPreview={};
    p->previewTime=0;
    p->openOutputLocked();
    p->state=p->base;
    p->running=true;
    try { p->worker=std::thread(&Impl::run,p.get()); }
    catch (...) { p->running=false; p->sink.close(); p->state=L"视频线程启动失败"; }
}
void NativeVideo::stop() {
    std::lock_guard lifecycle(p->lifecycle);
    p->shutdown();
}
void NativeVideo::preview(bool value,int fps) {
    std::lock_guard guard(p->lock);
    fps=std::clamp(fps,1,30);
    if (!p->running || (p->show==value && (!value || p->previewFps==fps))) return;
    p->show=value;
    p->previewFps=fps;
    p->previewTime=0;
    p->nextPreview={};
    if (!value) {
        Bytes().swap(p->image);
        if (!p->sink.reading) p->flushLocked();
    }
}
void NativeVideo::mirror(bool on) {
    std::lock_guard guard(p->lock);
    if (p->mirrored==on) return;
    p->mirrored=on;
    p->image.clear();
    p->nextPreview={};
}
bool NativeVideo::previewOnly() {
    std::lock_guard guard(p->lock);
    p->demandLocked();
    return p->running && !p->sink.reading;
}
void NativeVideo::submit(int kind,bool key,int turns,const uint8_t* data,size_t size) {
    std::lock_guard guard(p->lock);
    if (!p->demandLocked()) return;
    if (!data || !size || size>MaxPacket || kind<1 || kind>3 || turns<0 || turns>3) {
        ++p->failed;
        p->flushLocked();
        return;
    }
    if (kind==1) key=true;
    if (p->inputKind!=kind) {
        if (p->inputKind) p->flushLocked();
        p->inputKind=kind;
    }
    if (p->queue.size()>=4) p->flushLocked(false);
    if (p->resync && !key) { ++p->dropped; return; }
    try {
        p->queue.push_back({kind,turns,key,Bytes(data,data+size)});
        p->resync=false;
        p->wake.notify_one();
    } catch (...) {
        ++p->failed;
        p->flushLocked();
    }
}
int NativeVideo::demand() const { std::lock_guard guard(p->lock); return p->demandLocked(); }
bool NativeVideo::needKey() const { std::lock_guard guard(p->lock); return p->demandLocked() && p->resync; }
std::vector<uint8_t> NativeVideo::jpeg() const {
    std::lock_guard guard(p->lock);
    if (!p->show || GetTickCount64()-p->previewTime>2000) return {};
    return p->image;
}
std::wstring NativeVideo::status() const {
    std::lock_guard guard(p->lock);
    if (p->sink.view && !p->sink.reading && p->state==p->base)
        return p->show ? L"仅预览 · 等待应用使用 OBS 虚拟摄像头" : L"等待应用使用 OBS 虚拟摄像头";
    return p->state;
}
uint64_t NativeVideo::frames() const { std::lock_guard guard(p->lock); return p->received; }
uint64_t NativeVideo::drops() const { std::lock_guard guard(p->lock); return p->dropped; }
uint64_t NativeVideo::errors() const { std::lock_guard guard(p->lock); return p->failed; }
