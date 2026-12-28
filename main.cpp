// Taskbar snow - C++ / Direct3D 11 / DirectComposition
// Ctrl+Alt+S opens the menu, Ctrl+Alt+Q quits. Left-drag a ball to throw it, right-click to smash it.

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>
#include <d3d11.h>
#include <dxgi1_3.h>
#include <dcomp.h>
#include <d3dcompiler.h>
#include <dwmapi.h>
#include <dbghelp.h>
#include <shlobj.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>
#include <fstream>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "dcomp.lib")
#pragma comment(lib, "d3dcompiler.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "dbghelp.lib")

using Microsoft::WRL::ComPtr;
using std::max;
using std::min;

// ---- settings you can change ----
static const float LayerDepth = 11;     // flat snow on the taskbar
static const float MoundHeight = 24;    // extra height of the bumps on top
static const float ExtraHeight = 45;    // how much higher landed snow can pile
static const float WindowSnow = 0.65f;  // snow depth on windows, compared with the taskbar
static const float FillSpeed = 1.3f;    // how fast snow comes back
static const float MaxRadius = 45;      // biggest snowball you can roll from loose snow
static const float MergedRadius = 90;   // biggest snowball made by combining balls
static const float BreakSpeed = 800;    // a ball hitting faster than this shatters
static const int MaxBalls = 16;
static const int FlakeLevels[] = { 70, 160, 420, 900 };
static const int StormFlakes = 1500;
static const float FillLevels[] = { 0.6f, 1.0f, 2.5f, 4.0f };
static const float WindLevels[] = { 0, 55, 170, 360 };
static const float RealismLevels[] = { 0.0f, 0.65f, 1.0f, 1.35f };
// ---------------------------------

static const float PI = 3.14159265f;
static const UINT WM_TRAY = WM_APP + 1;
static const wchar_t* ControlClass = L"TaskbarSnowControl";
static const wchar_t* OverlayClass = L"TaskbarSnowOverlay";
static const wchar_t* GripClass = L"TaskbarSnowGrip";

// =====================================================================
// shaders
// =====================================================================
static const char* Shaders = R"HLSL(
cbuffer Frame : register(b0)
{
    float2 origin; float2 viewSize;
    float time; float scale; float2 pad;
    float4 atmosphere;                 // sun direction x/y, warmth, lighting strength
    float4 balls[96];              // 6 per ball: 5 of bumps, then sx, sy, squash, tint
};

float4 Project(float2 p)
{
    float2 n = (p - origin) / viewSize;
    return float4(n.x * 2 - 1, 1 - n.y * 2, 0, 1);
}
float Hash(float2 p) { return frac(sin(dot(p, float2(127.1, 311.7))) * 43758.5453); }
float Noise(float2 p)
{
    float2 i = floor(p), f = frac(p);
    f = f * f * (3 - 2 * f);
    return lerp(lerp(Hash(i), Hash(i + float2(1, 0)), f.x),
                lerp(Hash(i + float2(0, 1)), Hash(i + float2(1, 1)), f.x), f.y);
}
float Sparkle(float2 p, float cell)
{
    float2 id = floor(p / cell);
    float h = Hash(id);
    float2 d = frac(p / cell) - 0.5;
    float tw = pow(saturate(sin(time * (1.5 + h * 3) + h * 40)), 12);
    return step(0.93, h) * tw * saturate(1 - length(d) * 2.5);
}

// ---------- snow lying on surfaces ----------
struct GroundIn  { float2 pos : POS; float depth : BELOW; float height : HEIGHT; };
struct GroundOut { float4 sv : SV_Position; float2 world : WORLD; float depth : BELOW; float height : HEIGHT; };

GroundOut GroundVS(GroundIn v)
{
    GroundOut o;
    o.sv = Project(v.pos); o.world = v.pos; o.depth = v.depth; o.height = v.height;
    return o;
}
float4 GroundPS(GroundOut i) : SV_Target
{
    float a = saturate(i.depth + 0.5) * saturate(i.height);
    float grain = Noise(i.world / (3 * scale));
    float lumps = Noise(i.world / (14 * scale));
    float warmth = atmosphere.z;
    float3 c = lerp(float3(1, 1, 1), float3(0.80, 0.87, 0.97), saturate(i.depth / (34 * scale)));
    c -= (1 - lumps) * 0.06 + (1 - grain) * 0.03;
    c = lerp(c, float3(0.65, 0.73, 0.84), saturate(1.6 - abs(i.depth - 0.6)) * 0.55);
    float3 light = normalize(float3(atmosphere.xy, 0.72));
    float shade = 0.82 + 0.18 * saturate(dot(float3(0, -1, 1), light));
    c *= shade;
    c = lerp(c, float3(0.96, 0.78, 0.56), warmth * 0.08);
    c += Sparkle(i.world, 7 * scale) * (0.55 + atmosphere.w * 0.45);
    return float4(saturate(c) * a, a);
}

// ---------- everything else: one instanced quad ----------
struct SpriteIn
{
    float2 pos : POS; float2 ext : SIZE; float4 color : COL; float4 p : PARAM; uint type : TYPE;
};
struct SpriteOut
{
    float4 sv : SV_Position; float2 local : LOCAL; float2 world : WORLD;
    nointerpolation float2 ext : SIZE; nointerpolation float4 color : COL;
    nointerpolation float4 p : PARAM; nointerpolation uint type : TYPE;
};

SpriteOut SpriteVS(SpriteIn v, uint id : SV_VertexID)
{
    SpriteOut o;
    float2 corner = float2(id & 1, id >> 1) * 2 - 1;
    float2 local = corner * (v.ext + 1);
    float rot = v.type == 4 ? 0 : v.p.x;       // balls rotate in the pixel shader
    float c = cos(rot), s = sin(rot);
    float2 world = v.pos + float2(local.x * c - local.y * s, local.x * s + local.y * c);
    o.sv = Project(world); o.local = local; o.world = world;
    o.ext = v.ext; o.color = v.color; o.p = v.p; o.type = v.type;
    return o;
}

float Bump(int slot, float a)
{
    float t = frac(a / 6.2831853) * 18;
    int i = (int)t; float f = t - i;
    float v[4];
    [unroll] for (int k = 0; k < 4; k++)
    {
        int j = (i + k + 17) % 18;
        v[k] = balls[slot * 6 + j / 4][j % 4];
    }
    return 0.5 * (2 * v[1] + (v[2] - v[0]) * f + (2 * v[0] - 5 * v[1] + 4 * v[2] - v[3]) * f * f
                  + (3 * v[1] - v[0] - 3 * v[2] + v[3]) * f * f * f);
}

float4 SnowBall(SpriteOut i)
{
    int slot = (int)i.p.y;
    float R = i.p.z;
    float4 shape = balls[slot * 6 + 5];
    float2 p = i.local / float2(1 + shape.z, 1 - shape.z);
    float c = cos(i.p.x), s = sin(i.p.x);
    float2 q = float2(p.x * c + p.y * s, -p.x * s + p.y * c) / shape.xy;   // turns with the ball
    float len = length(q);
    float rim = R * Bump(slot, atan2(q.y, q.x));
    float a = saturate(rim - len + 0.5);
    if (a <= 0) return 0;

    float u = saturate(len / rim);
    float3 n = float3(p / max(length(p), 0.001) * u, sqrt(saturate(1 - u * u)));
    float2 grain = q / max(R * 0.16, 2.0) + slot * 17.0;
    float h = Noise(grain);
    n.xy += float2(Noise(grain + float2(0.3, 0)) - h, Noise(grain + float2(0, 0.3)) - h) * 0.9;
    n = normalize(n);

    float3 light = normalize(float3(atmosphere.xy, 0.62));
    float diff = saturate(dot(n, light) * 0.6 + 0.45);                     // wrapped, snow is soft
    float3 dark = shape.w < 0.5 ? float3(0.66, 0.75, 0.90) : shape.w < 1.5 ? float3(0.52, 0.70, 0.95) : float3(0.70, 0.66, 0.63);
    float3 col = lerp(dark, float3(1, 1, 1), diff);
    col += pow(saturate(dot(reflect(-light, n), float3(0, 0, 1))), 24) * 0.25;
    col += Sparkle(q, max(R * 0.13, 3.0)) * 1.2;
    col = lerp(col, float3(0.62, 0.72, 0.86), smoothstep(0.88, 1.0, u) * 0.55);
    return float4(saturate(col), a);
}

float Carrot(float2 p, float2 a, float2 b, float2 c)
{
    float2 e0 = b - a, e1 = c - b, e2 = a - c;
    float d0 = dot(p - a, normalize(float2(-e0.y, e0.x)));
    float d1 = dot(p - b, normalize(float2(-e1.y, e1.x)));
    float d2 = dot(p - c, normalize(float2(-e2.y, e2.x)));
    return saturate(min(d0, min(d1, d2)) + 0.5);
}

float4 SpritePS(SpriteOut i) : SV_Target
{
    float4 c = i.color;
    float2 h = max(i.ext, 0.5);
    float d = length(i.local / h);
    float px = (1 - d) * min(h.x, h.y);          // pixels inside the ellipse

    if (i.type == 0)          // flake: p.y = softness (depth blur)
    {
        float soft = max(i.p.y, 0.05);
        float a = saturate((1 - d) / soft + 0.5 * saturate(1 - soft));
        c.rgb = lerp(c.rgb, float3(0.66, 0.75, 0.86), smoothstep(0.55, 1.0, d) * (1 - soft));
        c.rgb += Sparkle(i.world, 5) * 0.5;
        c.a *= a;
    }
    else if (i.type == 1 || i.type == 6)          // capsule: streaks, twigs, glints
    {
        float2 q = i.local;
        q.x -= clamp(q.x, -(h.x - h.y), h.x - h.y);
        c.a *= saturate(h.y - length(q) + 0.5);
    }
    else if (i.type == 2)     // flying chunk
    {
        float lit = saturate(0.8 - dot(i.local / h, float2(0.3, 0.4)));
        c.rgb = lerp(float3(0.74, 0.82, 0.95), c.rgb, lit);
        c.a *= saturate(px + 0.5);
    }
    else if (i.type == 3)     // puff of powder
    {
        c.a *= saturate(1 - d) * (0.6 + 0.8 * Noise(i.local / (4 * scale)));
    }
    else if (i.type == 4)
    {
        c = SnowBall(i);
    }
    else if (i.type == 5)     // ellipse: p.y = softness
    {
        c.a *= i.p.y > 0 ? saturate((1 - d) / i.p.y) : saturate(px + 0.5);
    }
    else if (i.type == 7)     // carrot
    {
        c.a *= Carrot(i.local, float2(-h.x, -h.y), float2(h.x, h.y * 0.45), float2(-h.x, h.y));
    }
    else if (i.type == 9)     // blizzard fog: p.y = strength, p.z = drift
    {
        float2 q = i.world / (260 * scale) - float2(i.p.z, time * 0.08);
        float n = Noise(q) * 0.55 + Noise(q * 2.3 + 7) * 0.3 + Noise(q * 5.1) * 0.15;
        float low = saturate((i.local.y + h.y) / (2 * h.y));
        c.a = i.p.y * smoothstep(0.25, 0.85, n) * (0.12 + 0.3 * low * low);
    }
    c.a = saturate(c.a);
    return float4(saturate(c.rgb) * c.a, c.a);   // premultiplied for DirectComposition
}
)HLSL";

struct GroundVertex { float x, y, depth, height; };
struct Sprite { float x, y, hw, hh, r, g, b, a, rot, p1, p2, p3; UINT type; };
struct FrameData { float origin[2], view[2], time, scale, pad[2], atmosphere[4], balls[96][4]; };
static const UINT MaxSprites = 32768, MaxGround = 600000;

static void Check(HRESULT hr, const char* what)
{
    if (SUCCEEDED(hr)) return;
    char text[256];
    sprintf_s(text, "%s failed (0x%08X)", what, (unsigned)hr);
    throw std::runtime_error(text);
}

// =====================================================================
// graphics
// =====================================================================
struct Gfx
{
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<IDXGISwapChain2> swap;
    ComPtr<ID3D11RenderTargetView> target;
    ComPtr<IDCompositionDevice> comp;
    ComPtr<IDCompositionTarget> compTarget;
    ComPtr<IDCompositionVisual> visual;
    ComPtr<ID3D11VertexShader> groundVS, spriteVS;
    ComPtr<ID3D11PixelShader> groundPS, spritePS;
    ComPtr<ID3D11InputLayout> groundLayout, spriteLayout;
    ComPtr<ID3D11Buffer> groundBuffer, spriteBuffer, constants;
    ComPtr<ID3D11BlendState> blend;
    ComPtr<ID3D11RasterizerState> raster;
    HANDLE waitable = nullptr;

    static ComPtr<ID3DBlob> Compile(const char* entry, const char* model)
    {
        ComPtr<ID3DBlob> code, errors;
        HRESULT hr = D3DCompile(Shaders, strlen(Shaders), "snow.hlsl", nullptr, nullptr, entry, model,
                                D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
        if (FAILED(hr) && errors) throw std::runtime_error((const char*)errors->GetBufferPointer());
        Check(hr, entry);
        return code;
    }

    ComPtr<ID3D11Buffer> Dynamic(UINT bytes, UINT bind)
    {
        D3D11_BUFFER_DESC d = {};
        d.ByteWidth = bytes; d.Usage = D3D11_USAGE_DYNAMIC; d.BindFlags = bind; d.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        ComPtr<ID3D11Buffer> b;
        Check(device->CreateBuffer(&d, nullptr, &b), "CreateBuffer");
        return b;
    }

    void Init(HWND hwnd, UINT w, UINT h)
    {
        UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
#ifdef _DEBUG
        flags |= D3D11_CREATE_DEVICE_DEBUG;
#endif
        HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, nullptr, 0,
                                       D3D11_SDK_VERSION, &device, nullptr, &ctx);
        if (FAILED(hr))
            hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
                                   D3D11_SDK_VERSION, &device, nullptr, &ctx);
        Check(hr, "D3D11CreateDevice");

        ComPtr<IDXGIDevice> dxgi;
        ComPtr<IDXGIAdapter> adapter;
        ComPtr<IDXGIFactory2> factory;
        Check(device.As(&dxgi), "IDXGIDevice");
        Check(dxgi->GetAdapter(&adapter), "GetAdapter");
        Check(adapter->GetParent(IID_PPV_ARGS(&factory)), "GetParent");

        DXGI_SWAP_CHAIN_DESC1 sd = {};
        sd.Width = w; sd.Height = h; sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        sd.SampleDesc.Count = 1; sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; sd.BufferCount = 2;
        sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL; sd.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
        sd.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
        ComPtr<IDXGISwapChain1> first;
        Check(factory->CreateSwapChainForComposition(device.Get(), &sd, nullptr, &first), "CreateSwapChain");
        Check(first.As(&swap), "IDXGISwapChain2");
        swap->SetMaximumFrameLatency(1);
        waitable = swap->GetFrameLatencyWaitableObject();

        ComPtr<ID3D11Texture2D> back;
        Check(swap->GetBuffer(0, IID_PPV_ARGS(&back)), "GetBuffer");
        Check(device->CreateRenderTargetView(back.Get(), nullptr, &target), "CreateRenderTargetView");

        Check(DCompositionCreateDevice(dxgi.Get(), IID_PPV_ARGS(&comp)), "DCompositionCreateDevice");
        Check(comp->CreateTargetForHwnd(hwnd, TRUE, &compTarget), "CreateTargetForHwnd");
        Check(comp->CreateVisual(&visual), "CreateVisual");
        visual->SetContent(swap.Get());
        compTarget->SetRoot(visual.Get());
        Check(comp->Commit(), "Commit");

        auto gv = Compile("GroundVS", "vs_5_0"), gp = Compile("GroundPS", "ps_5_0");
        auto sv = Compile("SpriteVS", "vs_5_0"), sp = Compile("SpritePS", "ps_5_0");
        Check(device->CreateVertexShader(gv->GetBufferPointer(), gv->GetBufferSize(), nullptr, &groundVS), "GroundVS");
        Check(device->CreatePixelShader(gp->GetBufferPointer(), gp->GetBufferSize(), nullptr, &groundPS), "GroundPS");
        Check(device->CreateVertexShader(sv->GetBufferPointer(), sv->GetBufferSize(), nullptr, &spriteVS), "SpriteVS");
        Check(device->CreatePixelShader(sp->GetBufferPointer(), sp->GetBufferSize(), nullptr, &spritePS), "SpritePS");

        const auto V = D3D11_INPUT_PER_VERTEX_DATA;
        const auto I = D3D11_INPUT_PER_INSTANCE_DATA;
        D3D11_INPUT_ELEMENT_DESC ge[] = {
            { "POS", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, V, 0 },
            { "BELOW", 0, DXGI_FORMAT_R32_FLOAT, 0, 8, V, 0 },
            { "HEIGHT", 0, DXGI_FORMAT_R32_FLOAT, 0, 12, V, 0 } };
        D3D11_INPUT_ELEMENT_DESC se[] = {
            { "POS", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, I, 1 },
            { "SIZE", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 8, I, 1 },
            { "COL", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 16, I, 1 },
            { "PARAM", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 32, I, 1 },
            { "TYPE", 0, DXGI_FORMAT_R32_UINT, 0, 48, I, 1 } };
        Check(device->CreateInputLayout(ge, 3, gv->GetBufferPointer(), gv->GetBufferSize(), &groundLayout), "ground layout");
        Check(device->CreateInputLayout(se, 5, sv->GetBufferPointer(), sv->GetBufferSize(), &spriteLayout), "sprite layout");

        groundBuffer = Dynamic(MaxGround * sizeof(GroundVertex), D3D11_BIND_VERTEX_BUFFER);
        spriteBuffer = Dynamic(MaxSprites * sizeof(Sprite), D3D11_BIND_VERTEX_BUFFER);
        constants = Dynamic(sizeof(FrameData), D3D11_BIND_CONSTANT_BUFFER);

        D3D11_BLEND_DESC bd = {};
        auto& rt = bd.RenderTarget[0];
        rt.BlendEnable = TRUE;
        rt.SrcBlend = rt.SrcBlendAlpha = D3D11_BLEND_ONE;
        rt.DestBlend = rt.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
        rt.BlendOp = rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
        rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        Check(device->CreateBlendState(&bd, &blend), "CreateBlendState");

        D3D11_RASTERIZER_DESC rd = {};
        rd.FillMode = D3D11_FILL_SOLID; rd.CullMode = D3D11_CULL_NONE; rd.DepthClipEnable = TRUE;
        Check(device->CreateRasterizerState(&rd, &raster), "CreateRasterizerState");
    }

    void Release()
    {
        if (waitable) CloseHandle(waitable);
        *this = Gfx();
    }

    void Upload(ID3D11Buffer* b, const void* data, size_t bytes)
    {
        D3D11_MAPPED_SUBRESOURCE m;
        if (bytes && SUCCEEDED(ctx->Map(b, 0, D3D11_MAP_WRITE_DISCARD, 0, &m)))
        {
            memcpy(m.pData, data, bytes);
            ctx->Unmap(b, 0);
        }
    }

    HRESULT Draw(const FrameData& frame, const std::vector<GroundVertex>& ground, const std::vector<Sprite>& sprites)
    {
        UINT gn = (UINT)min<size_t>(ground.size(), MaxGround), sn = (UINT)min<size_t>(sprites.size(), MaxSprites);
        Upload(constants.Get(), &frame, sizeof frame);
        Upload(groundBuffer.Get(), ground.data(), gn * sizeof(GroundVertex));
        Upload(spriteBuffer.Get(), sprites.data(), sn * sizeof(Sprite));

        const float clear[4] = { 0, 0, 0, 0 };
        ctx->OMSetRenderTargets(1, target.GetAddressOf(), nullptr);
        ctx->ClearRenderTargetView(target.Get(), clear);
        D3D11_VIEWPORT vp = { 0, 0, frame.view[0], frame.view[1], 0, 1 };
        ctx->RSSetViewports(1, &vp);
        ctx->RSSetState(raster.Get());
        ctx->OMSetBlendState(blend.Get(), nullptr, 0xffffffff);
        ctx->VSSetConstantBuffers(0, 1, constants.GetAddressOf());
        ctx->PSSetConstantBuffers(0, 1, constants.GetAddressOf());

        UINT offset = 0, stride = sizeof(GroundVertex);
        ctx->IASetInputLayout(groundLayout.Get());
        ctx->IASetVertexBuffers(0, 1, groundBuffer.GetAddressOf(), &stride, &offset);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(groundVS.Get(), nullptr, 0);
        ctx->PSSetShader(groundPS.Get(), nullptr, 0);
        ctx->Draw(gn, 0);

        stride = sizeof(Sprite);
        ctx->IASetInputLayout(spriteLayout.Get());
        ctx->IASetVertexBuffers(0, 1, spriteBuffer.GetAddressOf(), &stride, &offset);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        ctx->VSSetShader(spriteVS.Get(), nullptr, 0);
        ctx->PSSetShader(spritePS.Get(), nullptr, 0);
        ctx->DrawInstanced(4, sn, 0, 0);       // flakes, balls, chunks, fog: one call

        return swap->Present(1, 0);
    }
};

// =====================================================================
// simulation
// =====================================================================
struct Surface
{
    HWND window = nullptr;
    float left = 0, y = 0, dx = 0, dy = 0;
    float friction = 0.55f;
    int width = 0, depth = 0;
    std::vector<float> snow, target;
    std::vector<char> visible;
    bool seen = false, alive = true;
    int Count() const { return (int)snow.size(); }
};
using SurfacePtr = std::shared_ptr<Surface>;

struct Ball
{
    float x = 0, y = 0, vx = 0, vy = 0, r = 0, angle = 0, spin = 0, sx = 1, sy = 1, squash = 0;
    float bumps[18] = {}, spotA[16] = {}, spotD[16] = {};
    int decor = 0, tint = 0, level = 0;
    SurfacePtr on;
    HWND grip = nullptr;          // invisible window that catches the mouse
    int gripSize = 0;
};

struct Flake { float x, y, speed, phase, push; int kind; };
struct Chunk { float x, y, vx, vy, r, age, life, snow; int bounces; bool spill; };
struct Puff { float x, y, r, age; };
struct Mark { float x, y, w, age, life; };
struct Icicle { float x, y, length, age; };
struct ReplayPoint { float x, y; double t; };
enum class WeatherMode { Snow, Rain, FreezingRain, Clear };

static float Clamp(float v, float lo, float hi) { return max(lo, min(hi, v)); }

static bool GetFrame(HWND h, RECT& r)
{
    return SUCCEEDED(DwmGetWindowAttribute(h, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof r)) || GetWindowRect(h, &r);
}

static std::wstring ClassOf(HWND h)
{
    wchar_t name[64] = {};
    GetClassNameW(h, name, 64);
    return name;
}

struct App
{
    struct DisplayArea { RECT bounds = {}, work = {}; };
    float S = 1;
    int step = 4;
    RECT screen = {}, work = {};
    HWND control = nullptr, overlay = nullptr;
    Gfx gfx;
    std::vector<DisplayArea> displays;
    std::vector<SurfacePtr> floors;
    std::map<HWND, SurfacePtr> windows;
    std::vector<SurfacePtr> surfaces;
    std::vector<std::unique_ptr<Ball>> balls;
    std::vector<Flake> flakes;
    std::vector<Chunk> chunks;
    std::vector<Puff> puffs;
    std::vector<Mark> marks;
    std::vector<Icicle> icicles;
    std::vector<ReplayPoint> replay;
    std::vector<std::vector<float>> undoSnow, redoSnow;
    std::vector<GroundVertex> ground;
    std::vector<Sprite> sprites;
    std::vector<float> snowScratch;
    std::vector<char> removeFlakes;
    std::mt19937 rng{ std::random_device{}() };
    LARGE_INTEGER freq = {}, start = {};
    double last = 0, lastScan = -1;
    float lastX = 0, carry = 0, grabX = 0, grabY = 0;
    float wind = 0, blizzardLeft = 0, nextBlizzard = 60, fog = 0, fogDrift = 0;
    float turbulence = 0, temperature = 0, wetness = 0;
    int snowLevel = 1, windLevel = 1, windSide = 0, realismLevel = 2, weatherPreset = 0;
    bool randomBlizzards = false, paused = false, hidden = false, meltEnabled = true, dayNight = true, windEnabled = true;
    bool layoutDirty = false;
    bool reduceMotion = false, photoMode = false, gpuParticles = false, recording = false, replaying = false;
    bool avalancheMode = true, snowmanMode = false, batterySaver = false, touchMode = true, auroraEnabled = true, moonEnabled = true;
    WeatherMode weatherMode = WeatherMode::Snow;
    float ice = 0;
    size_t replayCursor = 0;
    double replayStart = 0;
    float opacity = 1.0f;
    std::wstring dataDir;
    Ball* held = nullptr;
    Ball* rolling = nullptr;
    struct Sample { float x, y; double t; };
    std::vector<Sample> trail;

    float Rnd() { return std::uniform_real_distribution<float>(0.0f, 1.0f)(rng); }
    int Pick(int n) { return std::uniform_int_distribution<int>(0, n - 1)(rng); }
    void LoadSettings()
    {
        wchar_t appData[MAX_PATH] = {};
        GetEnvironmentVariableW(L"APPDATA", appData, MAX_PATH);
        dataDir = std::wstring(appData) + L"\\TaskbarSnow";
        CreateDirectoryW(dataDir.c_str(), nullptr);
        std::wstring path = dataDir + L"\\settings.ini";
        std::wifstream in(path);
        if (!in) return;
        int motion = 0, melt = 1, cycle = 1, gpu = 0, wind = 1, weather = 0, avalanche = 1, snowman = 0, battery = 0, touch = 1, aurora = 1, moon = 1;
        in >> weatherPreset >> snowLevel >> windLevel >> realismLevel >> melt >> cycle >> motion >> gpu >> opacity >> wind >> weather >> avalanche >> snowman >> battery >> touch >> aurora >> moon;
        meltEnabled = melt != 0; dayNight = cycle != 0; reduceMotion = motion != 0; gpuParticles = gpu != 0; windEnabled = wind != 0;
        weatherMode = (WeatherMode)max(0, min(3, weather)); avalancheMode = avalanche != 0; snowmanMode = snowman != 0;
        batterySaver = battery != 0; touchMode = touch != 0; auroraEnabled = aurora != 0; moonEnabled = moon != 0;
        snowLevel = max(0, min(3, snowLevel)); windLevel = max(0, min(3, windLevel));
        realismLevel = max(0, min(3, realismLevel)); weatherPreset = max(0, min(3, weatherPreset));
    }
    void SaveReplay()
    {
        if (dataDir.empty() || replay.empty()) return;
        std::wofstream out(dataDir + L"\\last_replay.txt");
        for (const auto& p : replay) out << p.t << L' ' << p.x << L' ' << p.y << L'\n';
    }
    void ToggleRecording()
    {
        if (recording) { recording = false; SaveReplay(); return; }
        replay.clear(); recording = true; replaying = false; replayStart = Now();
    }
    void PlayReplay()
    {
        replay.clear();
        std::wifstream in(dataDir + L"\\last_replay.txt");
        ReplayPoint p;
        while (in >> p.t >> p.x >> p.y) replay.push_back(p);
        if (!replay.empty()) { replayCursor = 0; replayStart = Now(); replaying = true; }
    }
    void SaveSettings()
    {
        if (dataDir.empty()) return;
        std::wofstream out(dataDir + L"\\settings.ini");
        out << weatherPreset << L' ' << snowLevel << L' ' << windLevel << L' ' << realismLevel << L' '
            << (meltEnabled ? 1 : 0) << L' ' << (dayNight ? 1 : 0) << L' ' << (reduceMotion ? 1 : 0) << L' '
            << (gpuParticles ? 1 : 0) << L' ' << opacity << L' ' << (windEnabled ? 1 : 0) << L' '
            << (int)weatherMode << L' ' << (avalancheMode ? 1 : 0) << L' ' << (snowmanMode ? 1 : 0) << L' '
            << (batterySaver ? 1 : 0) << L' ' << (touchMode ? 1 : 0) << L' ' << (auroraEnabled ? 1 : 0) << L' '
            << (moonEnabled ? 1 : 0) << L'\n';
    }
    double Now()
    {
        LARGE_INTEGER t;
        QueryPerformanceCounter(&t);
        return double(t.QuadPart - start.QuadPart) / freq.QuadPart;
    }

    void Init()
    {
        LoadSettings();
        flakes.reserve(StormFlakes * 2);
        chunks.reserve(1200);
        puffs.reserve(8);
        marks.reserve(256);
        icicles.reserve(120);
        ground.reserve(65536);
        sprites.reserve(8192);
        removeFlakes.reserve(StormFlakes * 2);
        SYSTEM_POWER_STATUS power = {};
        if (GetSystemPowerStatus(&power) && power.BatteryFlag != 128 && power.BatteryLifePercent <= 20)
            batterySaver = true;
        S = GetDpiForSystem() / 96.0f;
        step = max(3, (int)(4 * S));
        screen = { GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_YVIRTUALSCREEN),
                   GetSystemMetrics(SM_XVIRTUALSCREEN) + GetSystemMetrics(SM_CXVIRTUALSCREEN),
                   GetSystemMetrics(SM_YVIRTUALSCREEN) + GetSystemMetrics(SM_CYVIRTUALSCREEN) };
        displays.clear();
        EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR monitor, HDC, LPRECT, LPARAM data) -> BOOL
        {
            MONITORINFO info = { sizeof(info) };
            if (GetMonitorInfoW(monitor, &info))
                ((App*)data)->displays.push_back({ info.rcMonitor, info.rcWork });
            return TRUE;
        }, (LPARAM)this);
        work = screen;
        QueryPerformanceFrequency(&freq);
        QueryPerformanceCounter(&start);
        POINT cursor;
        if (GetCursorPos(&cursor)) lastX = (float)cursor.x;

        int w = screen.right - screen.left, h = screen.bottom - screen.top;
        overlay = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST |
                                  WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                                  OverlayClass, L"", WS_POPUP, screen.left, screen.top, w, h,
                                  nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!overlay) throw std::runtime_error("Could not create the overlay window");
        SetLayeredWindowAttributes(overlay, 0, 255, LWA_ALPHA);
        gfx.Init(overlay, w, h);
        ShowWindow(overlay, SW_SHOWNOACTIVATE);

        floors.clear();
        for (const DisplayArea& display : displays)
        {
            auto segment = std::make_shared<Surface>();
            int width = display.bounds.right - display.bounds.left;
            Shape(*segment, width, 1.0f);
            segment->left = (float)display.bounds.left;
            segment->y = (float)display.work.bottom;
            std::fill(segment->visible.begin(), segment->visible.end(), 1);
            floors.push_back(segment);
            surfaces.push_back(segment);
            snowScratch.reserve(max(snowScratch.capacity(), (size_t)segment->Count()));
        }

        for (int i = 0; i < FlakeLevels[snowLevel]; i++)
        {
            Flake f; Reset(f);
            f.y = screen.top + Rnd() * h;
            flakes.push_back(f);
        }
    }

    void RefreshLayout()
    {
        layoutDirty = false;
        RECT previous = screen;
        screen = { GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_YVIRTUALSCREEN),
                   GetSystemMetrics(SM_XVIRTUALSCREEN) + GetSystemMetrics(SM_CXVIRTUALSCREEN),
                   GetSystemMetrics(SM_YVIRTUALSCREEN) + GetSystemMetrics(SM_CYVIRTUALSCREEN) };
        displays.clear();
        EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR monitor, HDC, LPRECT, LPARAM data) -> BOOL
        {
            MONITORINFO info = { sizeof(info) };
            if (GetMonitorInfoW(monitor, &info))
                ((App*)data)->displays.push_back({ info.rcMonitor, info.rcWork });
            return TRUE;
        }, (LPARAM)this);
        work = screen;
        for (auto& b : balls) DestroyWindow(b->grip);
        balls.clear(); held = rolling = nullptr;
        surfaces.clear(); floors.clear(); windows.clear();
        flakes.clear(); chunks.clear(); puffs.clear(); marks.clear(); icicles.clear();
        if (overlay) DestroyWindow(overlay);
        gfx.Release();
        int w = screen.right - screen.left, h = screen.bottom - screen.top;
        overlay = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST |
                                  WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, OverlayClass, L"", WS_POPUP,
                                  screen.left, screen.top, w, h, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!overlay) throw std::runtime_error("Could not recreate the overlay window");
        SetLayeredWindowAttributes(overlay, 0, 255, LWA_ALPHA);
        gfx.Init(overlay, w, h);
        ShowWindow(overlay, hidden ? SW_HIDE : SW_SHOWNOACTIVATE);
        for (const DisplayArea& display : displays)
        {
            auto segment = std::make_shared<Surface>();
            Shape(*segment, display.bounds.right - display.bounds.left, 1.0f);
            segment->left = (float)display.bounds.left; segment->y = (float)display.work.bottom;
            std::fill(segment->visible.begin(), segment->visible.end(), 1);
            floors.push_back(segment); surfaces.push_back(segment);
        }
        int wanted = FlakeLevels[snowLevel];
        for (int i = 0; i < wanted; i++) { Flake f; Reset(f); f.y = screen.top + Rnd() * h; flakes.push_back(f); }
        lastScan = -1;
        last = Now();
        (void)previous;
    }

    // ---------- surfaces ----------
    void Shape(Surface& s, int width, float scale)
    {
        int n = width / step + 1;
        std::vector<float> snow(n), target(n);
        float shift = Rnd() * 500;
        for (int i = 0; i < n; i++)
        {
            float x = i * step / S + shift;
            float bump = 0.5f + 0.25f * sinf(x / 71) + 0.15f * sinf(x / 29 + 2) + 0.1f * sinf(x / 13 + 5);
            target[i] = (LayerDepth + MoundHeight * bump * bump) * scale * S;
            snow[i] = scale == 1.0f ? LayerDepth * 0.8f * S : 1.0f;
        }
        for (int i = 0; i < min(n, s.Count()); i++) snow[i] = s.snow[i];   // keep snow when resized
        s.snow = snow; s.target = target; s.visible.assign(n, 0); s.width = width;
        s.friction = scale == 1.0f ? 0.62f : 0.38f;
        s.depth = (int)(((LayerDepth + MoundHeight) * scale + ExtraHeight) * S) + 4;
    }

    int Col(const Surface& s, float x) { return max(0, min(s.Count() - 1, (int)((x - s.left) / step + 0.5f))); }
    bool Over(const Surface& s, float x) { return x >= s.left && x <= s.left + s.width && s.visible[Col(s, x)]; }

    bool IsFloor(const SurfacePtr& surface) const
    {
        return std::find(floors.begin(), floors.end(), surface) != floors.end();
    }

    SurfacePtr FloorAt(float x)
    {
        for (const auto& surface : floors)
            if (Over(*surface, x)) return surface;
        if (floors.empty()) return nullptr;
        SurfacePtr closest = floors.front();
        float distance = fabsf(x - (closest->left + closest->width * 0.5f));
        for (const auto& surface : floors)
        {
            float nextDistance = fabsf(x - (surface->left + surface->width * 0.5f));
            if (nextDistance < distance) { closest = surface; distance = nextDistance; }
        }
        return closest;
    }

    float Top(const Surface& s, float x)
    {
        float at = Clamp((x - s.left) / step, 0, (float)(s.Count() - 1));
        int i = (int)at, j = min(i + 1, s.Count() - 1);
        return s.y - (s.snow[i] + (s.snow[j] - s.snow[i]) * (at - i));
    }

    SurfacePtr Below(float x, float from)
    {
        SurfacePtr best = FloorAt(x);
        if (!best) return nullptr;
        float bestTop = Top(*best, x);
        for (auto& s : surfaces)
        {
            if (IsFloor(s) || !Over(*s, x)) continue;
            float t = Top(*s, x);
            if (t >= from && t < bestTop) { best = s; bestTop = t; }
        }
        return best;
    }

    float Dig(Surface& s, float from, float to, float keep)
    {
        float got = 0;
        for (int i = Col(s, min(from, to)); i <= Col(s, max(from, to)); i++)
            if (s.snow[i] > keep) { got += (s.snow[i] - keep) * step; s.snow[i] = keep; }
        return got / (S * S);
    }

    void Deposit(Surface& s, float x, float area, float spread)
    {
        if (!s.alive) return;
        int from = Col(s, x - spread), to = Col(s, x + spread);
        auto weight = [&](int i)
        {
            float d = (s.left + i * step - x) / spread, w = max(0.0f, 1 - d * d);
            return w * w;
        };
        float total = 0;
        for (int i = from; i <= to; i++) total += weight(i);
        if (total <= 0) return;
        for (int i = from; i <= to; i++)
            s.snow[i] += area * weight(i) / (total * step);
    }

    struct Scan { App* app; std::vector<RECT> above; };

    static BOOL CALLBACK ScanProc(HWND h, LPARAM l)
    {
        Scan& scan = *(Scan*)l;
        App& a = *scan.app;
        if (!IsWindowVisible(h) || IsIconic(h)) return TRUE;
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        if (pid == GetCurrentProcessId()) return TRUE;
        int cloaked = 0;
        DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof cloaked);
        LONG ex = GetWindowLongW(h, GWL_EXSTYLE);
        if (cloaked || (ex & WS_EX_TRANSPARENT)) return TRUE;
        std::wstring cls = ClassOf(h);
        if (cls == L"Progman" || cls == L"WorkerW" || cls.rfind(L"Shell_", 0) == 0) return TRUE;
        RECT r;
        if (!GetFrame(h, r)) return TRUE;
        int w = r.right - r.left, ht = r.bottom - r.top;
        if (w < 2 || ht < 2) return TRUE;

        if (!(ex & WS_EX_TOOLWINDOW) && !IsZoomed(h) && w > 140 * a.S && ht > 60 * a.S && GetWindowTextLengthW(h) > 0
            && r.top > a.work.top + 40 * a.S && r.top < a.work.bottom - 30 * a.S)
        {
            SurfacePtr& s = a.windows[h];
            if (!s)
            {
                s = std::make_shared<Surface>();
                s->window = h; s->left = (float)r.left; s->y = r.top + 1.0f;
            }
            if (s->snow.empty() || s->width != w) a.Shape(*s, w, WindowSnow);
            s->seen = true;
            for (int i = 0; i < s->Count(); i++)
            {
                POINT p = { r.left + min(w - 1, i * a.step), r.top - 3 };
                bool visible = p.x >= a.work.left && p.x < a.work.right;
                for (size_t k = 0; visible && k < scan.above.size(); k++)
                    if (PtInRect(&scan.above[k], p)) visible = false;
                s->visible[i] = visible;
            }
            a.surfaces.push_back(s);
        }
        scan.above.push_back(r);
        return TRUE;
    }

    void ScanWindows()
    {
        Scan scan{ this, {} };
        surfaces.clear();
        for (auto& pair : windows) pair.second->seen = false;
        EnumWindows(ScanProc, (LPARAM)&scan);
        for (const auto& segment : floors) surfaces.push_back(segment);
        for (auto it = windows.begin(); it != windows.end();)
        {
            if (it->second->seen) { ++it; continue; }
            SurfacePtr lost = it->second;
            it = windows.erase(it);
            lost->alive = false;
            Avalanche(*lost);
        }
    }

    // follow moving windows; true when one was closed, minimised or maximised
    bool FollowWindows(float dt)
    {
        bool lost = false;
        for (auto& pair : windows)
        {
            Surface& s = *pair.second;
            s.dx = s.dy = 0;
            RECT r;
            if (!IsWindowVisible(s.window) || IsIconic(s.window) || IsZoomed(s.window)) lost = true;
            else if (GetFrame(s.window, r))
            {
                s.dx = r.left - s.left; s.dy = r.top + 1 - s.y;
                s.left = (float)r.left; s.y = r.top + 1.0f;
                if (hypotf(s.dx, s.dy) / dt > 420 * S && r.right - r.left == s.width) Shake(s, dt);
            }
        }
        return lost;
    }

    void Shake(Surface& s, float dt)
    {
        for (int k = 0; k < 8; k++)
        {
            int i = Pick(s.Count());
            if (!s.visible[i] || s.snow[i] < 4 * S) continue;
            float x = s.left + i * step;
            float area = Dig(s, x - 8 * S, x + 8 * S, s.snow[i] * 0.5f) * S * S;
            AddChunk(x, s.y - s.snow[i] - 4 * S, -s.dx / dt * 0.15f, -(40 + Rnd() * 120) * S, (2 + Rnd() * 3) * S, area, 4);
        }
    }

    void Avalanche(const Surface& s)
    {
        int cols = max((int)ceilf(11 * S / step), s.Count() / 70 + 1);
        for (int i = 0; i < s.Count(); i += cols)
        {
            float area = 0, deepest = 0;
            for (int k = i; k < min(s.Count(), i + cols); k++)
                if (s.visible[k]) { area += s.snow[k] * step; deepest = max(deepest, s.snow[k]); }
            if (deepest < 2 * S) continue;
            for (int part = 0; part < 8; part++)
            {
                float r = Clamp(deepest * (0.25f + Rnd() * 0.3f), 1.8f * S, 7 * S);
                size_t had = chunks.size();
                AddChunk(s.left + i * step + Rnd() * cols * step, s.y - Rnd() * deepest, (Rnd() * 45 - 22) * S, -(20 + Rnd() * 80) * S, r, area / 8, 5);
                if (chunks.size() > had) chunks.back().bounces = 1;
            }
        }
    }

    bool FullScreen()
    {
        HWND h = GetForegroundWindow();
        if (!h) return false;
        std::wstring cls = ClassOf(h);
        if (cls == L"Progman" || cls == L"WorkerW") return false;
        RECT r;
        if (!GetWindowRect(h, &r)) return false;
        return r.left <= screen.left && r.top <= screen.top && r.right >= screen.right && r.bottom >= screen.bottom;
    }

    // ---------- flakes and pieces ----------
    void Reset(Flake& f)
    {
        const DisplayArea& display = displays[Pick((int)displays.size())];
        f.x = display.bounds.left + Rnd() * (display.bounds.right - display.bounds.left);
        f.y = display.bounds.top - 5 - Rnd() * 60; f.push = 0;
        if (weatherMode == WeatherMode::Rain) f.kind = 5;
        else if (weatherMode == WeatherMode::FreezingRain) f.kind = 6;
        else f.kind = Pick(5);
        f.speed = (28 + f.kind * 12 + Rnd() * 20) * S;
        f.phase = Rnd() * 6.28f;
    }

    void AddChunk(float x, float y, float vx, float vy, float r, float snow, float life)
    {
        if (chunks.size() >= 1200) chunks.erase(chunks.begin());
        SurfacePtr floor = FloorAt(x);
        if (!floor) return;
        chunks.push_back({ Clamp(x, floor->left + 3.0f, floor->left + floor->width - 3.0f), max(screen.top + 3.0f, y),
                           vx, vy, r, 0, life * (0.7f + Rnd() * 0.5f), snow, 0, false });
    }

    void AddSpill(float x, float y, float vx, float vy, float r, float snow)
    {
        if (chunks.size() >= 1200) chunks.erase(chunks.begin());
        if (!FloorAt(x)) return;
        chunks.push_back({ x, max(screen.top + 3.0f, y), vx, vy, r, 0, 4.0f + Rnd() * 3.0f, snow, 0, true });
    }

    void AddPuff(float x, float y, float r)
    {
        if (puffs.size() < 8) puffs.push_back({ x, y, r, 0 });
    }

    void UpdateEffects(float dt)
    {
        float drag = powf(0.4f, dt);
        size_t kept = 0;
        for (size_t i = 0; i < chunks.size(); i++)
        {
            Chunk& c = chunks[i];
            c.age += dt;
            float before = c.y;
            if (c.spill) c.vx *= drag;
            else c.vx = (wind * 0.5f + turbulence * fabsf(wind) * 0.25f) + (c.vx - wind * 0.5f) * drag;
            c.vy = c.vy * drag + 1000 * S * dt;
            c.x += c.vx * dt; c.y += c.vy * dt;
            SurfacePtr floor = FloorAt(c.x);
            bool beyondEdge = !floor || (c.spill && (c.x < floor->left - c.r || c.x > floor->left + floor->width + c.r));
            bool onScreen = !c.spill || floor != nullptr;
            if (!c.spill && floor && (c.x < floor->left + 2 || c.x > floor->left + floor->width - 2))
            {
                c.vx = -c.vx * 0.4f;
                c.x = Clamp(c.x, floor->left + 2.0f, floor->left + floor->width - 2.0f);
            }
            bool done = c.age >= c.life || beyondEdge;
            if (c.vy > 0 && onScreen && !beyondEdge)
            {
                SurfacePtr s = Below(c.x, before - 4 * S);
                float g = Top(*s, c.x);
                if (c.y + c.r >= g)
                {
                    if (c.bounces == 0 && c.vy > 160 * S) { c.bounces++; c.y = g - c.r; c.vy = -c.vy * 0.25f; c.vx *= 0.5f; }
                    else { Deposit(*s, c.x, c.snow * (1.0f + wetness * 0.35f), 14 * S); done = true; }
                }
            }
            if (!done)
            {
                if (kept != i) chunks[kept] = c;
                kept++;
            }
        }
        chunks.resize(kept);
        kept = 0;
        for (size_t i = 0; i < puffs.size(); i++)
        {
            puffs[i].age += dt;
            if (puffs[i].age < 0.45f)
            {
                if (kept != i) puffs[kept] = puffs[i];
                kept++;
            }
        }
        puffs.resize(kept);
        kept = 0;
        for (size_t i = 0; i < marks.size(); i++)
        {
            marks[i].age += dt;
            if (marks[i].age < marks[i].life)
            {
                if (kept != i) marks[kept] = marks[i];
                kept++;
            }
        }
        marks.resize(kept);
        kept = 0;
        for (size_t i = 0; i < icicles.size(); i++)
        {
            icicles[i].age += dt;
            if (temperature > 0) icicles[i].length = max(0.0f, icicles[i].length - temperature * 2.5f * S * dt);
            if (icicles[i].length >= 2 * S && icicles[i].age <= 1800)
            {
                if (kept != i) icicles[kept] = icicles[i];
                kept++;
            }
        }
        icicles.resize(kept);
    }

    void UpdateDecor(float dt)
    {
        if (reduceMotion) return;
        if (temperature < -0.15f && wetness > 0.2f && icicles.size() < 120 && Rnd() < dt * 0.08f)
        {
            int displayIndex = displays.empty() ? -1 : Pick((int)displays.size());
            float x = displayIndex < 0 ? (float)screen.left : (float)displays[displayIndex].bounds.left;
            if (displayIndex >= 0) x += Rnd() * (displays[displayIndex].bounds.right - displays[displayIndex].bounds.left);
            SurfacePtr s = Below(x, screen.top + 40 * S);
            if (s && !IsFloor(s) && Over(*s, x)) icicles.push_back({ x, Top(*s, x), (5 + Rnd() * 22) * S, 0 });
        }
        if (weatherPreset == 3 && Rnd() < dt * 0.3f)
        {
            SurfacePtr s = FloorAt((float)screen.left + Rnd() * (screen.right - screen.left));
            if (s) marks.push_back({ s->left + Rnd() * s->width, s->y - 5 * S, (4 + Rnd() * 12) * S, 0, 8 });
        }
    }

    void SpillEdges(float dt)
    {
        for (auto& sp : surfaces)
        {
            Surface& s = *sp;
            if (!s.alive || s.Count() < 2) continue;
            int edges[2] = { 0, s.Count() - 1 };
            for (int side = 0; side < 2; side++)
            {
                int i = edges[side];
                int inward = side == 0 ? 1 : s.Count() - 2;
                float excess = s.snow[i] - s.snow[inward] - 24.0f * S;
                if (excess <= 0) continue;
                float halfScreen = (work.bottom - work.top) * 0.5f;
                float heightBoost = s.snow[i] >= halfScreen ? 6.0f + s.snow[i] / max(1.0f, halfScreen) : 1.0f;
                float speed = 100.0f * S * dt * heightBoost * (1.0f + excess / (20.0f * S));
                float amount = min(excess, speed);
                s.snow[i] -= amount;
                s.snow[inward] += amount * 0.9f;
                amount *= 0.1f;
                float direction = side == 0 ? -1.0f : 1.0f;
                float x = s.left + i * step + direction * 2.0f * S;
                AddSpill(x, s.y - s.snow[i], 0, 0, (1.4f + Rnd() * 1.6f) * S, amount);
            }
        }
    }

    void SpreadSnow(Surface& s, float dt)
    {
        if (s.Count() < 3) return;
        float slopeLimit = 24.0f * S;
        float transfer = 250.0f * S * dt;
        int passes = blizzardLeft > 0 || fabsf(wind) > 250 * S ? 6 : 2;
        for (int pass = 0; pass < passes; pass++)
        for (int i = 0; i < s.Count(); i++)
        {
            int neighbor = i == 0 ? 1 : i == s.Count() - 1 ? s.Count() - 2 :
                           (s.snow[i - 1] < s.snow[i + 1] ? i - 1 : i + 1);
            float excess = s.snow[i] - s.snow[neighbor] - slopeLimit;
            if (excess > 0)
            {
                float halfScreen = (work.bottom - work.top) * 0.5f;
                float heightBoost = s.snow[i] >= halfScreen ? 6.0f + s.snow[i] / max(1.0f, halfScreen) : 1.0f;
                float speed = transfer * heightBoost * (1.0f + excess / (20.0f * S));
                float amount = min(excess, speed);
                s.snow[i] -= amount;
                s.snow[neighbor] += amount;
            }
        }
    }

    // ---------- snowballs ----------
    Ball* NewBall()
    {
        auto b = std::make_unique<Ball>();
        int kind = Pick(5);               // 0 round, 1 lumpy, 2 egg, 3 flat, 4 misshapen
        float rough = kind == 1 ? 0.13f : 0.035f;
        if (kind == 2) { b->sx = 0.86f; b->sy = 1.14f; }
        if (kind == 3) { b->sx = 1.15f; b->sy = 0.85f; }
        for (float& v : b->bumps) v = 1 + (Rnd() * 2 - 1) * rough;
        if (kind == 4)
        {
            int at = Pick(18);
            float amount = Pick(2) == 0 ? 0.35f : -0.25f;
            for (int k = -2; k <= 2; k++) b->bumps[(at + k + 18) % 18] += amount * (1 - abs(k) / 3.0f);
        }
        for (int i = 0; i < 16; i++) { b->spotA[i] = Rnd() * 6.28f; b->spotD[i] = sqrtf(Rnd()) * 0.8f; }
        int tint = Pick(10);
        b->tint = tint < 6 ? 0 : (tint < 8 ? 1 : 2);
        b->decor = snowmanMode ? 3 : Pick(10);              // snowman mode guarantees face details
        b->angle = b->decor == 3 ? 0 : Rnd() * 6.28f;
        b->grip = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE,
                                  GripClass, L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        SetLayeredWindowAttributes(b->grip, 0, 1, LWA_ALPHA);      // 1/255: unseen but clickable
        SetWindowLongPtrW(b->grip, GWLP_USERDATA, (LONG_PTR)b.get());
        balls.push_back(std::move(b));
        return balls.back().get();
    }

    void Remove(Ball* b)
    {
        if (b == rolling) rolling = nullptr;
        if (b == held) held = nullptr;
        for (size_t i = 0; i < balls.size(); i++)
            if (balls[i].get() == b)
            {
                SetWindowLongPtrW(b->grip, GWLP_USERDATA, 0);
                DestroyWindow(b->grip);
                balls.erase(balls.begin() + i);
                return;
            }
    }

    void Grab(Ball* b)
    {
        POINT p; GetCursorPos(&p);
        held = b; rolling = nullptr; b->on = nullptr; b->level = 0; trail.clear();
        grabX = b->x - p.x; grabY = b->y - p.y;
        b->vx = b->vy = 0;
    }

    void Grow(Ball& b, float area)
    {
        float r = b.r / S;
        b.r = min(max(MaxRadius, r), sqrtf(r * r + area * 0.55f / PI)) * S;
    }

    void Merge(Ball* big)
    {
        for (int i = (int)balls.size() - 1; i >= 0; i--)
        {
            Ball* other = balls[i].get();
            if (other == big || other == held) continue;
            float ex = other->x - big->x, ey = other->y - big->y, reach = (big->r + other->r) * 0.98f + 2 * S;
            if (ex * ex + ey * ey > reach * reach) continue;
            big->r = max(big->r, min(MergedRadius * S, hypotf(big->r, other->r)));
            AddPuff((big->x + other->x) / 2, (big->y + other->y) / 2, other->r * 0.7f);
            Remove(other);
        }
    }

    // lowest point of the ball's outline below its centre
    float Foot(const Ball& b)
    {
        float low = 0, c = cosf(b.angle), s = sinf(b.angle);
        for (int i = 0; i < 18; i++)
        {
            float a = i * PI * 2 / 18;
            float x = cosf(a) * b.r * b.bumps[i] * b.sx, y = sinf(a) * b.r * b.bumps[i] * b.sy;
            low = max(low, (x * s + y * c) * (1 - b.squash));
        }
        return low;
    }

    bool AtEdge(const Ball& b)
    {
        SurfacePtr floor = FloorAt(b.x);
        return !floor || b.x - b.r <= floor->left + 1 || b.x + b.r >= floor->left + floor->width - 1 || b.y - b.r <= screen.top + 1;
    }

    // surface is null when the ball did not shatter on one
    void Break(Ball* target, SurfacePtr surface)
    {
        Ball b = *target;                 // copy: the original is about to be deleted
        Remove(target);
        float area = PI * b.r * b.r, inPieces = area * 0.85f;
        if (surface) { Deposit(*surface, b.x, area * 0.6f, b.r * 2.6f); inPieces = area * 0.35f; }
        AddPuff(b.x, b.y, b.r);
        int count = min(96, 28 + (int)(b.r / S / 1.1f));
        for (int i = 0; i < count; i++)
        {
            float a = Rnd() * 6.283f, dist = sqrtf(Rnd()), speed = (60 + Rnd() * 240) * S, big = Rnd();
            float vx = cosf(a) * speed + b.vx * 0.3f, vy = sinf(a) * speed * 0.7f;
            if (surface) vy = -fabsf(vy) - Rnd() * 90 * S;
            SurfacePtr floor = FloorAt(b.x);
            if (floor && b.x - b.r <= floor->left + 2) vx = fabsf(vx);
            if (floor && b.x + b.r >= floor->left + floor->width - 2) vx = -fabsf(vx);
            if (b.y - b.r <= screen.top + 2) vy = fabsf(vy);
            AddChunk(b.x + cosf(a) * dist * b.r, b.y + sinf(a) * dist * b.r, vx, vy,
                     (1.3f + big * big * big * 6) * S, inPieces / count, 1.6f);
        }
    }

    // balls bump, bounce, shove each other and stack
    void Collide()
    {
        for (size_t i = 0; i < balls.size(); i++)
        for (size_t j = i + 1; j < balls.size(); j++)
        {
            Ball* a = balls[i].get();
            Ball* c = balls[j].get();
            if (a == held || c == held || a == rolling || c == rolling) continue;
            Ball* high = a->y < c->y ? a : c;
            Ball* low = high == a ? c : a;
            float ex = high->x - low->x, ey = high->y - low->y;
            float d = hypotf(ex, ey), reach = (high->r + low->r) * 0.93f;
            if (d >= reach) continue;
            if (d < 0.01f) { d = 0.01f; ex = 0.01f; }
            float nx = ex / d, ny = ey / d;
            float mh = high->r * high->r, ml = low->r * low->r, share = ml / (mh + ml);
            float closing = (high->vx - low->vx) * nx + (high->vy - low->vy) * ny;
            if (closing < -BreakSpeed * S) { Break(mh < ml ? high : low, nullptr); return; }

            if (fabsf(ex) < reach * 0.55f && ey < 0 && closing > -250 * S)
            {
                // resting on top: stay put, so snowmen don't wobble apart
                high->y = low->y - sqrtf(reach * reach - ex * ex);
                high->vy = low->vy; high->vx = low->vx; high->spin = 0; high->on = low->on;
                high->level = low->level + 1;
                if (high->level >= 2 && high->decor != 3)
                {
                    high->decor = 3; high->angle = 0;
                    low->decor = 5; low->angle = 0;
                }
                continue;
            }
            float overlap = reach - d;
            high->x += nx * overlap * share; high->y += ny * overlap * share;
            low->x -= nx * overlap * (1 - share); low->y -= ny * overlap * (1 - share);
            if (closing < 0)
            {
                float impulse = -1.25f * closing / (1 / mh + 1 / ml);
                high->vx += nx * impulse / mh; high->vy += ny * impulse / mh;
                low->vx -= nx * impulse / ml; low->vy -= ny * impulse / ml;
                high->spin = high->vx / high->r; low->spin = low->vx / low->r;
            }
        }
    }

    void Physics(float dt)
    {
        // balls ride along with the window they sit on
        for (auto& p : balls)
        {
            Ball* b = p.get();
            if (b == held || b == rolling || !b->on || IsFloor(b->on)) continue;
            if (!b->on->alive || !Over(*b->on, b->x - b->on->dx)) { b->on = nullptr; continue; }
            if (fabsf(b->on->dx) / dt > 1500 * S || b->on->dy / dt > 900 * S)
            {
                b->vx = b->on->dx / dt * 0.5f; b->vy = min(0.0f, b->on->dy / dt * 0.3f); b->on = nullptr;   // flung off
                continue;
            }
            b->x += b->on->dx; b->y += b->on->dy;
        }

        float h = dt / 3;
        for (int pass = 0; pass < 3; pass++)
        {
            for (int i = (int)balls.size() - 1; i >= 0; i--)
            {
                if (i >= (int)balls.size()) continue;
                Ball* b = balls[i].get();
                if (b == held || b == rolling) continue;
                float foot = Foot(*b), before = b->y + foot;
                b->vy += 1500 * S * h;
                b->vx += (wind - b->vx) * h * min(1.0f, 3 * S / b->r) * (fabsf(wind) > 100 * S ? 1.0f : 0.2f);
                b->x += b->vx * h; b->y += b->vy * h;
                if (AtEdge(*b)) { Break(b, nullptr); continue; }
                SurfacePtr s = Below(b->x, before - 8 * S);
                float g = Top(*s, b->x);
                if (b->y + foot >= g - 0.5f)
                {
                    float hit = b->vy;
                    b->y = g - foot;
                    if (hit > BreakSpeed * S) { Break(b, s); continue; }
                    if (hit > 120 * S) b->squash = min(0.22f, hit / (BreakSpeed * S) * 0.25f);
                    if (hit > 90 * S) AddPuff(b->x, g - 2 * S, Clamp(b->r * (0.25f + hit / (BreakSpeed * S)), 5 * S, 30 * S));
                    if (hit > 180 * S) Deposit(*s, b->x, PI * b->r * b->r * 0.035f, b->r * 0.8f);
                    if (hit > 0.65f * BreakSpeed * S && b->r > 12 * S)
                    {
                        float lost = PI * b->r * b->r * 0.2f;   // a rough landing knocks a piece off
                        b->r *= 0.89f;
                        for (int k = 0; k < 6; k++)
                            AddChunk(b->x + (Rnd() * 2 - 1) * b->r, g - 4 * S, (Rnd() * 2 - 1) * 200 * S, -(70 + Rnd() * 150) * S, (2.5f + Rnd() * 3) * S, lost / 6, 2);
                    }
                    if (hit > 260 * S)
                    {
                        Deposit(*s, b->x, PI * b->r * b->r * 0.16f, b->r * 1.8f);
                        for (int k = 0; k < 8; k++)
                            AddChunk(b->x + (Rnd() * 2 - 1) * b->r, g - 3 * S, (Rnd() * 2 - 1) * 130 * S, -(40 + Rnd() * 110) * S, (1.2f + Rnd() * 1.8f) * S, 0, 1);
                    }
                    b->vy = hit > 170 * S ? -hit * 0.24f : 0;
                    b->on = s; b->level = 0;
                    // roll down slopes in the snow
                    float slope = (Top(*s, b->x + b->r * 0.6f) - Top(*s, b->x - b->r * 0.6f)) / (b->r * 1.2f);
                    b->vx += Clamp(slope, -0.8f, 0.8f) * 600 * S * h;
                    b->vx *= powf(b->on ? b->on->friction : (wetness > 0.65f ? 0.38f : 0.5f), h * (1.0f + realismLevel * 0.2f));
                    if (fabsf(b->vx) < 7 * S && fabsf(slope) < 0.18f) b->vx = 0;
                    else if (fabsf(b->vx) > 30 * S)
                    {
                        Grow(*b, Dig(*s, b->x - b->vx * h, b->x, (1.5f + wetness) * S));
                        if (puffs.size() < 8 && Rnd() < 0.35f) AddPuff(b->x - b->vx * h, g - b->r * 0.25f, b->r * 0.22f);
                    }
                    b->spin = b->vx / b->r;
                }
                else b->on = nullptr;
                b->angle += b->spin * h;
            }
            Collide();
        }
    }

    // ---------- the mouse ----------
    void Mouse(POINT m, float dx, float mvx, float dt, double now)
    {
        float mx = (float)m.x, my = (float)m.y;
        if (held)
        {
            // remember the last tenth of a second, so a throw goes where you flicked it
            trail.push_back({ mx, my, now });
            while (trail.size() > 2 && now - trail[0].t > 0.09) trail.erase(trail.begin());
            held->x = mx + grabX; held->y = my + grabY;
            float span = max(0.016f, (float)(now - trail[0].t));
            held->vx = Clamp((mx - trail[0].x) / span, -2800 * S, 2800 * S);
            held->vy = Clamp((my - trail[0].y) / span, -2800 * S, 2800 * S);
            rolling = nullptr; carry = 0;
            int button = GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON;
            if (!(GetAsyncKeyState(button) & 0x8000)) { held->spin = held->vx / held->r; held = nullptr; }
            else if (AtEdge(*held)) Break(held, nullptr);
            return;
        }

        bool sliding = fabsf(dx) >= 1;

        // touching a resting ball takes hold of it
        if (!rolling && sliding)
            for (auto& p : balls)
            {
                Ball* b = p.get();
                float ex = mx - b->x, ey = my - b->y, reach = b->r + 6 * S;
                if (ex * ex + ey * ey > reach * reach || (b->x - mx) * dx <= 0) continue;
                float bottom = b->y + Foot(*b);
                SurfacePtr under = Below(b->x, bottom - 10 * S);
                if (fabsf(Top(*under, b->x) - bottom) > 12 * S) continue;
                rolling = b; b->on = under; b->level = 0; carry = 0;
                break;
            }

        if (rolling)
        {
            SurfacePtr on = rolling->on;
            if (!on || !on->alive || my > on->y + 20 * S || my < on->y - 2 * rolling->r - 60 * S
                || fabsf(mx - rolling->x) > rolling->r + 90 * S) rolling = nullptr;   // it keeps its speed
            else { Push(rolling, mx, dx, mvx, dt); return; }
        }

        // brushing loose snow until there is enough for a new ball
        SurfacePtr touched;
        for (auto& s : surfaces)
            if (Over(*s, mx) && my <= s->y + 14 * S && my >= Top(*s, mx) - 8 * S) { touched = s; break; }
        if (!touched) { carry = 0; return; }
        if (!sliding) return;
        if (touchMode && marks.size() < 180 && Rnd() < dt * 3.0f)
            marks.push_back({ mx, Top(*touched, mx) + 1.0f * S, (2.0f + Rnd() * 4.0f) * S, 0, 5 });

        float dir = dx > 0 ? 1.0f : -1.0f;
        float brushDx = Clamp(dx, -250 * S, 250 * S);
        carry += Dig(*touched, mx - brushDx - 6 * S, mx + 6 * S, 1.5f * S);
        if (carry <= 230) return;
        if ((int)balls.size() >= MaxBalls) Remove(balls[0].get());
        Ball* fresh = NewBall();
        fresh->r = 6 * S; Grow(*fresh, carry);
        carry = 0;
        fresh->x = mx + dir * fresh->r * 0.85f; fresh->on = touched; fresh->vx = Clamp(mvx, -900 * S, 900 * S);
        fresh->y = Top(*touched, fresh->x) - Foot(*fresh);
        rolling = fresh;
    }

    // the pointer pushes the ball from behind, so you can also turn it around
    void Push(Ball* b, float mx, float dx, float mvx, float dt)
    {
        SurfacePtr on = b->on;
        float old = b->x, gap = b->r * 0.85f;
        bool right = dx > 0 && mx <= b->x && mx + gap > b->x;
        bool left = dx < 0 && mx >= b->x && mx - gap < b->x;
        if (right || left)
        {
            float goal = right ? mx + gap : mx - gap;
            b->x += (goal - b->x) * min(1.0f, dt * 28);
            b->vx = Clamp(mvx, -900 * S, 900 * S);
        }
        else
        {
            b->x += b->vx * dt;
            b->vx *= powf(0.25f, dt);
        }
        float moved = b->x - old;
        if (moved != 0)
        {
            float sign = moved > 0 ? 1.0f : -1.0f;
            Grow(*b, Dig(*on, old, b->x + sign * b->r * 0.35f, 1.5f * S));
            b->angle += moved / b->r;
            if (fabsf(moved) / dt > 220 * S && Rnd() < 0.35f * dt * 64)    // spray
                AddChunk(b->x - sign * b->r * 0.8f, Top(*on, b->x) - 3 * S, -sign * Rnd() * 90 * S, -(40 + Rnd() * 90) * S, (1 + Rnd() * 1.6f) * S, 0, 0.7f);
            if (marks.size() < 180 && fabsf(moved) > 2 * S)
                marks.push_back({ b->x, Top(*on, b->x) + 1.5f * S, b->r * 0.55f, 0, 12 });
        }
        b->vy = 0; b->spin = b->vx / b->r;
        if (Over(*on, b->x)) b->y = Top(*on, b->x) - Foot(*b);
        Merge(b);
        if (AtEdge(*b)) Break(b, nullptr);
        else if (!Over(*on, b->x)) { b->on = nullptr; rolling = nullptr; }   // rolled off the end
    }

    // ---------- drawing ----------
    void Add(UINT type, float x, float y, float hw, float hh, COLORREF c, float a = 1,
             float rot = 0, float p1 = 0, float p2 = 0, float p3 = 0)
    {
        sprites.push_back({ x, y, hw, hh, GetRValue(c) / 255.0f, GetGValue(c) / 255.0f, GetBValue(c) / 255.0f, a,
                            rot, p1, p2, p3, type });
    }

    void Line(float x1, float y1, float x2, float y2, float width, COLORREF c, float a = 1, UINT type = 6)
    {
        float half = width / 2;
        Add(type, (x1 + x2) / 2, (y1 + y2) / 2, hypotf(x2 - x1, y2 - y1) / 2 + half, half, c, a, atan2f(y2 - y1, x2 - x1));
    }

    void BuildGround()
    {
        ground.clear();
        for (auto& sp : surfaces)
        {
            const Surface& s = *sp;
            for (int k = 0; k + 1 < s.Count(); k++)
            {
                if (!s.visible[k] || !s.visible[k + 1]) continue;
                float h0 = s.snow[k] > 0.6f ? s.snow[k] : 0, h1 = s.snow[k + 1] > 0.6f ? s.snow[k + 1] : 0;
                if (h0 == 0 && h1 == 0) continue;
                float x0 = s.left + k * step, x1 = x0 + step;
                GroundVertex a = { x0, s.y - h0 - 1, -1, h0 }, b = { x1, s.y - h1 - 1, -1, h1 };
                GroundVertex c = { x0, s.y, h0, h0 }, d = { x1, s.y, h1, h1 };
                ground.push_back(a); ground.push_back(b); ground.push_back(c);
                ground.push_back(c); ground.push_back(b); ground.push_back(d);
            }
        }
    }

    void DrawBall(const Ball& b, int slot)
    {
        float r = b.r, x = b.x, y = b.y, c = cosf(b.angle), s = sinf(b.angle);
        Add(4, x, y, r * 1.7f, r * 1.7f, RGB(255, 255, 255), 1, b.angle, (float)slot, r);
        // turn a point given relative to the unrotated ball
        auto at = [&](float lx, float ly) { return POINT{ (LONG)lroundf(x + lx * c - ly * s), (LONG)lroundf(y + lx * s + ly * c) }; };

        if (b.decor == 0)
        {
            COLORREF twig = RGB(110, 78, 50);
            Line(x + c * r * 0.6f, y + s * r * 0.6f, x + c * r * 1.55f, y + s * r * 1.55f, 2.2f * S, twig);
            float tx = x + c * r * 1.2f, ty = y + s * r * 1.2f;
            Line(tx, ty, tx + cosf(b.angle + 0.8f) * r * 0.35f, ty + sinf(b.angle + 0.8f) * r * 0.35f, 2.2f * S, twig);
        }
        for (int k = 0; k < 4 && b.decor == 1; k++)
            Add(5, x + cosf(b.spotA[k] + b.angle) * r * 0.65f, y + sinf(b.spotA[k] + b.angle) * r * 0.65f,
                r * 0.1f, r * 0.08f, RGB(100, 100, 112));
        for (int k = 0; k < 3 && b.decor == 4; k++)
        {
            float px = x + cosf(b.spotA[k] + b.angle) * r * 0.55f, py = y + sinf(b.spotA[k] + b.angle) * r * 0.55f, d = r * 0.14f;
            Line(px - d, py, px + d, py, 1.2f * S, RGB(120, 185, 245));
            Line(px, py - d, px, py + d, 1.2f * S, RGB(120, 185, 245));
        }
        for (int side = -1; side <= 1 && b.decor == 5; side += 2)
        {
            COLORREF arm = RGB(105, 72, 45);
            Line(x + side * r * 0.75f, y, x + side * r * 1.6f, y - r * 0.55f, 2.4f * S, arm);
            Line(x + side * r * 1.25f, y - r * 0.32f, x + side * r * 1.6f, y - r * 0.2f, 2.4f * S, arm);
        }
        if (b.decor == 2)
        {
            POINT p = at(-r * 0.55f, -r * 0.06f);
            Add(5, (float)p.x, (float)p.y, r * 0.3f, r * 0.14f, RGB(150, 110, 60), 1, b.angle);
        }
        if (b.decor == 3)
        {
            POINT e1 = at(-r * 0.31f, -r * 0.26f), e2 = at(r * 0.27f, -r * 0.26f), n = at(r * 0.325f, r * 0.03f);
            Add(5, (float)e1.x, (float)e1.y, r * 0.09f, r * 0.09f, RGB(45, 45, 55));
            Add(5, (float)e2.x, (float)e2.y, r * 0.09f, r * 0.09f, RGB(45, 45, 55));
            Add(7, (float)n.x, (float)n.y, r * 0.375f, r * 0.11f, RGB(240, 130, 40), 1, b.angle);
        }
    }

    void Render(bool stormy, double now)
    {
        BuildGround();
        sprites.clear();
        COLORREF white = RGB(248, 251, 255);

        for (auto& b : balls)     // soft contact shadows
        {
            if (!b->on || b.get() == held || b->level > 0 || !b->on->alive) continue;
            Add(5, b->x, Top(*b->on, b->x), b->r * 1.15f, 5 * S, RGB(110, 140, 185), 0.45f, 0, 0.6f);
        }

        for (const Mark& m : marks)
            Add(3, m.x, m.y, m.w, 2.0f * S, RGB(125, 155, 195), 0.28f * (1 - m.age / m.life));
        for (const Icicle& i : icicles)
            Line(i.x, i.y, i.x + turbulence * i.length * 0.08f, i.y + i.length, 2.2f * S, RGB(180, 220, 255), 0.75f, 1);
        if (dayNight && temperature < -0.05f)
        {
            float night = Clamp(-temperature, 0.0f, 1.0f);
            float moonPhase = 0.5f + 0.5f * sinf((float)now / 180.0f);
            if (moonEnabled) Add(3, work.right - 110 * S, work.top + 90 * S, 18 * S + moonPhase * 8 * S,
                                 18 * S + moonPhase * 8 * S, RGB(220, 235, 255), 0.18f * night + moonPhase * 0.12f);
            if (auroraEnabled)
            {
                float screenWidth = (float)(work.right - work.left);
                for (int k = 0; k < 5; k++)
                    Line(work.left + (k + 1) * screenWidth / 6, work.top + 90 * S + sinf((float)now * 0.2f + k) * 18 * S,
                         work.left + (k + 1) * screenWidth / 6 + 70 * S, work.top + 70 * S, 3 * S,
                         RGB(90, 210, 190), 0.12f * night, 6);
            }
        }

        for (const Flake& f : flakes)
        {
            if (f.kind >= 5)
            {
                float length = f.kind == 6 ? 9.0f : 15.0f;
                Line(f.x, f.y, f.x - wind * 0.012f, f.y + length * S, 1.2f * S,
                     f.kind == 6 ? RGB(190, 220, 255) : RGB(125, 170, 210), 0.6f, 1);
                continue;
            }
            if (stormy)
            {
                float tx = (wind + f.push) * 0.03f, ty = f.speed * 0.03f;
                Line(f.x, f.y, f.x - tx, f.y - ty, 1.6f * S, RGB(245, 250, 255), 0.85f, 1);
                continue;
            }
            float r = (1.3f + f.kind * 0.6f) * S;
            float soft = 0.1f, alpha = 0.95f;
            if (f.kind == 0) { soft = 0.45f; alpha = 0.7f; }              // far away
            if (f.kind == 4) { soft = 0.85f; alpha = 0.75f; r *= 1.6f; }  // close, out of focus
            Add(0, f.x, f.y, r, r, white, alpha, 0, soft);
        }

        for (const Chunk& c : chunks)
            Add(2, c.x, c.y, c.r, c.r * 0.9f, white, Clamp((c.life - c.age) / 0.4f, 0, 1));

        for (const Puff& p : puffs)
        {
            float t = p.age / 0.45f, ease = 1 - (1 - t) * (1 - t), r = p.r * (0.8f + 1.9f * ease);
            Add(3, p.x, p.y, r, r, white, 0.85f * (1 - t));
        }

        FrameData frame = {};
        frame.origin[0] = (float)work.left; frame.origin[1] = (float)work.top;
        frame.view[0] = (float)(work.right - work.left); frame.view[1] = (float)(work.bottom - work.top);
        frame.time = (float)fmod(now, 3600.0); frame.scale = S;
        float sun = dayNight ? sinf((float)fmod(now / 90.0, 6.2831853)) : 0.7f;
        frame.atmosphere[0] = -0.5f + sun * 0.35f;
        frame.atmosphere[1] = -0.65f - sun * 0.15f;
        frame.atmosphere[2] = max(0.0f, temperature);
        frame.atmosphere[3] = 0.75f + realismLevel * 0.15f;

        for (int i = 0; i < (int)balls.size() && i < MaxBalls; i++)
        {
            const Ball& b = *balls[i];
            for (int k = 0; k < 18; k++) frame.balls[i * 6 + k / 4][k % 4] = b.bumps[k];
            float* shape = frame.balls[i * 6 + 5];
            shape[0] = b.sx; shape[1] = b.sy; shape[2] = b.squash; shape[3] = (float)b.tint;
            DrawBall(b, i);
        }

        if (fog > 0.01f)
            Add(9, work.left + frame.view[0] / 2, work.top + frame.view[1] / 2, frame.view[0] / 2, frame.view[1] / 2,
                RGB(225, 235, 248), 1, 0, fog, fogDrift);

        HRESULT hr = gfx.Draw(frame, ground, sprites);
        if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET ||
            hr == DXGI_ERROR_DEVICE_HUNG || hr == DXGI_ERROR_DRIVER_INTERNAL_ERROR)    // driver update or device recovery
        {
            gfx.Release();
            gfx.Init(overlay, (UINT)(screen.right - screen.left), (UINT)(screen.bottom - screen.top));
        }
    }

    // keep the invisible grab windows on top of their balls
    void PlaceGrips()
    {
        for (auto& b : balls)
        {
            int size = max(4, (int)(b->r * 2));
            SetWindowPos(b->grip, HWND_TOPMOST, (int)lroundf(b->x) - size / 2, (int)lroundf(b->y) - size / 2, size, size,
                         SWP_NOACTIVATE | SWP_NOZORDER | SWP_SHOWWINDOW);
            if (abs(size - b->gripSize) > 1)
            {
                SetWindowRgn(b->grip, CreateEllipticRgn(0, 0, size, size), TRUE);
                b->gripSize = size;
            }
        }
    }

    void SetHidden(bool on)
    {
        if (on == hidden) return;
        hidden = on;
        ShowWindow(overlay, on ? SW_HIDE : SW_SHOWNOACTIVATE);
        for (auto& b : balls) ShowWindow(b->grip, on ? SW_HIDE : SW_SHOWNOACTIVATE);
        if (on)
        {
            chunks.clear(); puffs.clear();
            if (held) { held->vx = held->vy = held->spin = 0; held->on = nullptr; }
            held = nullptr;
            rolling = nullptr;
        }
        carry = 0;
        trail.clear();
        POINT cursor;
        if (GetCursorPos(&cursor)) lastX = (float)cursor.x;
    }

    void Clear()
    {
        undoSnow.clear(); redoSnow.clear();
        for (const auto& s : surfaces) undoSnow.push_back(s->snow);
        while (!balls.empty()) Remove(balls.back().get());
        carry = 0; chunks.clear(); puffs.clear();
        for (auto& s : surfaces) std::fill(s->snow.begin(), s->snow.end(), 0.0f);
    }
    void RestoreSnapshot(std::vector<std::vector<float>>& snapshot)
    {
        if (snapshot.size() != surfaces.size()) return;
        redoSnow.clear();
        for (const auto& s : surfaces) redoSnow.push_back(s->snow);
        for (size_t k = 0; k < surfaces.size(); k++)
            if (snapshot[k].size() == surfaces[k]->snow.size()) surfaces[k]->snow = snapshot[k];
    }
    void UndoSnow() { if (!undoSnow.empty()) RestoreSnapshot(undoSnow); }
    void RedoSnow() { if (!redoSnow.empty()) RestoreSnapshot(redoSnow); }
    float SnowDepth() const
    {
        float total = 0;
        for (const auto& s : surfaces)
            for (float v : s->snow) total += v;
        return total / max(1.0f, S * S * 1000.0f);
    }
    void SaveScene()
    {
        if (dataDir.empty()) return;
        std::wofstream out(dataDir + L"\\scene.txt");
        out << surfaces.size() << L'\n';
        for (const auto& s : surfaces)
        {
            out << s->left << L' ' << s->y << L' ' << s->snow.size();
            for (float v : s->snow) out << L' ' << v;
            out << L'\n';
        }
    }
    void LoadScene()
    {
        if (dataDir.empty()) return;
        std::wifstream in(dataDir + L"\\scene.txt");
        size_t count = 0;
        if (!(in >> count) || count != surfaces.size()) return;
        struct SceneSurface { std::vector<float> snow; };
        std::vector<SceneSurface> saved(count);
        for (size_t k = 0; k < count; k++)
        {
            float left = 0, y = 0; size_t n = 0;
            const Surface& surface = *surfaces[k];
            if (!(in >> left >> y >> n) || !std::isfinite(left) || !std::isfinite(y) || n != surface.snow.size()
                || fabsf(left - surface.left) > 1.0f || fabsf(y - surface.y) > 1.0f) return;
            saved[k].snow.resize(n);
            for (float& depth : saved[k].snow)
                if (!(in >> depth) || !std::isfinite(depth) || depth < 0) return;
        }
        std::wstring extra;
        if (in >> extra) return;
        for (size_t k = 0; k < count; k++) surfaces[k]->snow.swap(saved[k].snow);
    }

    void Screenshot()
    {
        if (dataDir.empty()) return;
        ComPtr<ID3D11Texture2D> source;
        if (FAILED(gfx.swap->GetBuffer(0, IID_PPV_ARGS(&source)))) return;
        D3D11_TEXTURE2D_DESC d = {}; source->GetDesc(&d); d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> copy;
        if (FAILED(gfx.device->CreateTexture2D(&d, nullptr, &copy))) return;
        gfx.ctx->CopyResource(copy.Get(), source.Get());
        D3D11_MAPPED_SUBRESOURCE mapped = {};
        if (FAILED(gfx.ctx->Map(copy.Get(), 0, D3D11_MAP_READ, 0, &mapped))) return;
        SYSTEMTIME t; GetLocalTime(&t);
        wchar_t name[128]; swprintf_s(name, L"\\screenshot_%04u%02u%02u_%02u%02u%02u.bmp", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
        std::ofstream out(dataDir + name, std::ios::binary);
        BITMAPFILEHEADER file = {}; BITMAPINFOHEADER info = {};
        info.biSize = sizeof(info); info.biWidth = (LONG)d.Width; info.biHeight = -(LONG)d.Height; info.biPlanes = 1; info.biBitCount = 32; info.biCompression = BI_RGB;
        file.bfType = 0x4D42; file.bfOffBits = sizeof(file) + sizeof(info); file.bfSize = file.bfOffBits + d.Width * d.Height * 4;
        out.write((char*)&file, sizeof(file)); out.write((char*)&info, sizeof(info));
        for (UINT y = 0; y < d.Height; y++) out.write((char*)mapped.pData + y * mapped.RowPitch, d.Width * 4);
        gfx.ctx->Unmap(copy.Get(), 0);
    }

    // ---------- one frame ----------
    void Tick()
    {
        if (layoutDirty) RefreshLayout();
        double now = Now();
        float dt = Clamp((float)(now - last), 0.001f, 0.05f);
        last = now;
        bool hide = paused || FullScreen();
        SetHidden(hide);
        if (hide) return;
        if (FollowWindows(dt) || now - lastScan > 0.12) { ScanWindows(); lastScan = now; }
        float frames = dt * 64;           // how many of the old 15 ms ticks this frame is worth

        if (randomBlizzards && blizzardLeft <= 0)
        {
            nextBlizzard -= dt;
            if (nextBlizzard <= 0) { blizzardLeft = 20 + Rnd() * 15; nextBlizzard = 60 + Rnd() * 120; }
        }
        bool storm = blizzardLeft > 0;
        if (storm) blizzardLeft -= dt;
        fog += ((storm ? 1.0f : 0.0f) - fog) * min(1.0f, dt * 0.6f);

        int side = windSide != 0 ? windSide : (sin(now / 17) >= 0 ? 1 : -1);
        if (weatherPreset == 1) { snowLevel = 0; windLevel = 0; }
        if (weatherPreset == 2) { snowLevel = 2; windLevel = 2; }
        if (weatherPreset == 3) { snowLevel = 3; windLevel = 3; }
        float strength = storm ? 560 : WindLevels[windLevel];
        float gust = 1 + 0.35f * (float)sin(now * 1.3) + 0.2f * (float)sin(now * 3.1);
        turbulence += ((float)sin(now * 2.7) * 0.65f + (float)sin(now * 6.3) * 0.35f) * dt * 2.0f;
        turbulence = Clamp(turbulence, -1.0f, 1.0f);
        float turbulentWind = side * strength * gust + turbulence * strength * 0.55f * RealismLevels[realismLevel];
        if (!windEnabled) turbulentWind = 0;
        wind += (turbulentWind * S - wind) * min(1.0f, dt * (0.9f + realismLevel * 0.25f));
        fogDrift += wind / (260 * S) * dt * 0.5f;

        float sun = dayNight ? sinf((float)fmod(now / 90.0, 6.2831853)) : 0.7f;
        temperature = dayNight ? sun * 0.8f - 0.25f : -0.15f;
        wetness = Clamp(wetness + (temperature > 0 ? dt * 0.035f : -dt * 0.06f), 0.0f, 1.0f);

        int wanted = weatherMode == WeatherMode::Clear ? 0 : (storm ? StormFlakes : FlakeLevels[snowLevel]);
        if (batterySaver) wanted = min(wanted, 180);
        if (gpuParticles) wanted = min(StormFlakes * 2, wanted * 2);
        for (int k = 0; k < 14 && (int)flakes.size() < wanted; k++) { Flake f; Reset(f); flakes.push_back(f); }
        bool trimFlakes = flakes.size() > (size_t)wanted;

        POINT m; GetCursorPos(&m);
        if (recording) replay.push_back({ (float)m.x, (float)m.y, Now() - replayStart });
        if (replaying && replayCursor < replay.size())
        {
            double elapsed = Now() - replayStart;
            while (replayCursor + 1 < replay.size() && replay[replayCursor + 1].t <= elapsed) replayCursor++;
            m.x = (LONG)replay[replayCursor].x; m.y = (LONG)replay[replayCursor].y;
            if (replayCursor + 1 >= replay.size()) replaying = false;
        }
        float dx = m.x - lastX, mvx = dx / dt;
        lastX = (float)m.x;

        Mouse(m, dx, mvx, dt, now);
        for (auto& b : balls) b->squash *= powf(0.002f, dt);
        Physics(dt);
        UpdateEffects(dt);
        UpdateDecor(dt);

        float decay = powf(0.95f, frames);
        size_t remainingFlakes = flakes.size();
        if (trimFlakes) removeFlakes.assign(remainingFlakes, 0);
        for (int i = (int)flakes.size() - 1; i >= 0; i--)
        {
            Flake& f = flakes[i];
            float ex = f.x - m.x, ey = f.y - m.y, before = f.y;
            if (ex * ex + ey * ey < 2500 * S * S) f.push += Clamp(mvx * 0.15f, -90 * S, 90 * S) * frames;
            f.push *= decay;
            f.phase += dt * 1.5f;
            float wobble = sinf(f.phase) * (14 + f.kind * 4) * S + cosf(f.phase * 0.63f) * turbulence * 22 * S;
            f.x += (wind * (0.6f + f.kind * 0.12f) + f.push + wobble) * dt;
            f.y += sinf(f.phase * 0.71f) * (2 + f.kind) * S * dt;
            f.y += f.speed * (storm ? 2.6f : 1.0f) * dt;
            SurfacePtr floor = FloorAt(f.x);
            if (!floor || f.y >= Top(*Below(f.x, before), f.x))
            {
                if (trimFlakes && remainingFlakes > (size_t)wanted) { removeFlakes[i] = 1; remainingFlakes--; }
                else Reset(f);
            }
        }
        if (trimFlakes)
        {
            size_t keptFlakes = 0;
            for (size_t i = 0; i < flakes.size(); i++)
                if (!removeFlakes[i])
                {
                    if (keptFlakes != i) flakes[keptFlakes] = flakes[i];
                    keptFlakes++;
                }
            flakes.resize(keptFlakes);
        }

        float rate = (storm ? 7 : FillLevels[snowLevel]) * FillSpeed * RealismLevels[realismLevel] * S * dt;
        if (weatherMode == WeatherMode::Rain || weatherMode == WeatherMode::Clear) rate = 0;
        if (weatherMode == WeatherMode::FreezingRain) rate *= 0.25f;
        float drift = min(0.25f, fabsf(wind) / S * 0.015625f * 0.02f);
        float smooth = min(0.5f, 0.06f * frames);
        for (auto& sp : surfaces)
        {
            Surface& s = *sp;
            int n = s.Count();
            for (int i = 0; i < n; i++)
                s.snow[i] += rate * (0.4f + Rnd() * 1.2f);
            if (drift > 0.01f)            // wind pushes the top of the snow into drifts
                for (int k = 1; k < n - 1; k++)
                {
                    int i = wind > 0 ? n - 1 - k : k, next = wind > 0 ? i + 1 : i - 1;
                    float move = max(0.0f, s.snow[i] - 6 * S) * drift * 0.2f * frames;
                    s.snow[i] -= move; s.snow[next] += move;
                }
            snowScratch.resize(n);
            std::copy(s.snow.begin(), s.snow.end(), snowScratch.begin());
            for (int i = 1; i < n - 1; i++)
                s.snow[i] += ((snowScratch[i - 1] + snowScratch[i + 1]) / 2 - snowScratch[i]) * smooth;
            if (avalancheMode)
                for (int i = 1; i < n - 1; i++)
                {
                    float slope = s.snow[i] - s.snow[i + (s.snow[i] > s.snow[i - 1] ? -1 : 1)];
                    if (slope > 14 * S)
                    {
                        int down = s.snow[i] > s.snow[i - 1] ? i - 1 : i + 1;
                        float slide = min(slope * 0.08f * frames, s.snow[i] - 2 * S);
                        if (slide > 0) { s.snow[i] -= slide; s.snow[down] += slide; }
                    }
                }
            if (meltEnabled && temperature > 0)
                for (int i = 0; i < n; i++)
                    s.snow[i] = max(0.0f, s.snow[i] - temperature * (0.35f + wetness) * S * dt);
            SpreadSnow(s, dt);
        }
        SpillEdges(dt);

        Render(fabsf(wind) > 250 * S, now);
        PlaceGrips();
    }

    // ---------- tray and menu ----------
    static HICON SnowIcon()
    {
        BITMAPINFO bi = {};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = 32; bi.bmiHeader.biHeight = -32;
        bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
        DWORD* px = nullptr;
        HBITMAP color = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, (void**)&px, nullptr, 0);
        for (int y = 0; y < 32; y++)
            for (int x = 0; x < 32; x++)
            {
                float ex = x - 15.5f, ey = y - 15.5f, d = hypotf(ex, ey);
                DWORD c = d <= 15.5f ? 0xFF4682B4 : 0;
                for (int k = 0; k < 3; k++)
                {
                    float a = k * PI / 3 + PI / 2;
                    if (d <= 11 && fabsf(ex * sinf(a) - ey * cosf(a)) <= 1.5f) c = 0xFFFFFFFF;
                }
                px[y * 32 + x] = c;
            }
        BYTE zero[128] = {};
        HBITMAP mask = CreateBitmap(32, 32, 1, 1, zero);
        ICONINFO ii = { TRUE, 0, 0, mask, color };
        HICON icon = CreateIconIndirect(&ii);
        DeleteObject(color); DeleteObject(mask);
        return icon;
    }

    NOTIFYICONDATAW TrayData()
    {
        NOTIFYICONDATAW n = {};
        n.cbSize = sizeof n; n.hWnd = control; n.uID = 1;
        return n;
    }

    void AddTray(bool announce)
    {
        static HICON icon = SnowIcon();
        NOTIFYICONDATAW n = TrayData();
        n.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
        n.uCallbackMessage = WM_TRAY; n.hIcon = icon;
        wcscpy_s(n.szTip, L"Taskbar snow");
        Shell_NotifyIconW(NIM_ADD, &n);
        if (!announce) return;
        n.uFlags = NIF_INFO; n.dwInfoFlags = NIIF_INFO;
        wcscpy_s(n.szInfoTitle, L"Taskbar snow is running");
        wcscpy_s(n.szInfo, L"Ctrl+Alt+S opens the menu. Ctrl+Alt+Q quits.");
        Shell_NotifyIconW(NIM_MODIFY, &n);
    }

    static void Choices(HMENU menu, const wchar_t* title, const wchar_t* const* names, int count, int selected, UINT base)
    {
        HMENU sub = CreatePopupMenu();
        for (int i = 0; i < count; i++) AppendMenuW(sub, MF_STRING, base + i, names[i]);
        CheckMenuRadioItem(sub, 0, count - 1, selected, MF_BYPOSITION);
        AppendMenuW(menu, MF_POPUP, (UINT_PTR)sub, title);
    }

    void ShowMenu()
    {
        static const wchar_t* snow[] = { L"Light", L"Normal", L"Heavy", L"Very heavy" };
        static const wchar_t* winds[] = { L"Calm", L"Breeze", L"Strong", L"Gale" };
        static const wchar_t* dirs[] = { L"To the left", L"Changing", L"To the right" };
        static const wchar_t* quality[] = { L"Subtle", L"Detailed", L"Realistic", L"Cinematic" };
        static const wchar_t* weather[] = { L"Classic winter", L"Cold clear", L"Heavy snowfall", L"Blizzard night" };
        static const wchar_t* precipitation[] = { L"Snow", L"Rain", L"Freezing rain", L"Clear" };
        HMENU menu = CreatePopupMenu();
        Choices(menu, L"Snowfall", snow, 4, snowLevel, 100);
        Choices(menu, L"Wind", winds, 4, windLevel, 200);
        Choices(menu, L"Wind direction", dirs, 3, windSide + 1, 300);
        Choices(menu, L"Realism quality", quality, 4, realismLevel, 500);
        Choices(menu, L"Weather preset", weather, 4, weatherPreset, 600);
        Choices(menu, L"Precipitation", precipitation, 4, (int)weatherMode, 700);
        AppendMenuW(menu, MF_STRING | (meltEnabled ? MF_CHECKED : 0), 501, L"Snow melt in warm light");
        AppendMenuW(menu, MF_STRING | (dayNight ? MF_CHECKED : 0), 502, L"Day/night lighting cycle");
        AppendMenuW(menu, MF_STRING | (windEnabled ? 0 : MF_CHECKED), 616, L"No wind");
        AppendMenuW(menu, MF_STRING | (avalancheMode ? MF_CHECKED : 0), 617, L"Avalanches and slides");
        AppendMenuW(menu, MF_STRING | (snowmanMode ? MF_CHECKED : 0), 618, L"Snowman building mode");
        AppendMenuW(menu, MF_STRING | (batterySaver ? MF_CHECKED : 0), 619, L"Battery saver");
        AppendMenuW(menu, MF_STRING | (moonEnabled ? MF_CHECKED : 0), 621, L"Moonlight and moon phases");
        AppendMenuW(menu, MF_STRING | (auroraEnabled ? MF_CHECKED : 0), 622, L"Aurora");
        AppendMenuW(menu, MF_STRING, 623, L"Save snow scene");
        AppendMenuW(menu, MF_STRING, 624, L"Load snow scene");
        AppendMenuW(menu, MF_STRING, 625, L"Show snow depth");
        AppendMenuW(menu, MF_STRING, 626, L"Undo snow change");
        AppendMenuW(menu, MF_STRING, 627, L"Redo snow change");
        AppendMenuW(menu, MF_STRING | (reduceMotion ? MF_CHECKED : 0), 610, L"Reduce motion");
        AppendMenuW(menu, MF_STRING | (gpuParticles ? MF_CHECKED : 0), 611, L"High-density particle mode");
        AppendMenuW(menu, MF_STRING | (photoMode ? MF_CHECKED : 0), 612, L"Photo mode");
        AppendMenuW(menu, MF_STRING, 613, L"Save screenshot");
        AppendMenuW(menu, MF_STRING | (recording ? MF_CHECKED : 0), 614, L"Record interaction replay");
        AppendMenuW(menu, MF_STRING, 615, L"Play last replay");
        AppendMenuW(menu, MF_STRING, 400, L"Big blizzard now (30 seconds)");
        AppendMenuW(menu, MF_STRING | (randomBlizzards ? MF_CHECKED : 0), 401, L"Random blizzards");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, 402, L"Pause / resume");
        AppendMenuW(menu, MF_STRING, 403, L"Clear snow");
        AppendMenuW(menu, MF_STRING, 404, L"Quit");
        POINT p; GetCursorPos(&p);
        SetForegroundWindow(control);
        UINT id = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, p.x, p.y, 0, control, nullptr);
        DestroyMenu(menu);
        if (id >= 100 && id < 104) { snowLevel = id - 100; weatherPreset = 0; }
        else if (id >= 200 && id < 204) { windLevel = id - 200; weatherPreset = 0; }
        else if (id >= 300 && id < 303) windSide = (int)id - 301;
        else if (id == 501) meltEnabled = !meltEnabled;
        else if (id == 502) dayNight = !dayNight;
        else if (id == 616) windEnabled = !windEnabled;
        else if (id == 617) avalancheMode = !avalancheMode;
        else if (id == 618) snowmanMode = !snowmanMode;
        else if (id == 619) batterySaver = !batterySaver;
        else if (id == 621) moonEnabled = !moonEnabled;
        else if (id == 622) auroraEnabled = !auroraEnabled;
        else if (id == 623) SaveScene();
        else if (id == 624) LoadScene();
        else if (id == 625)
        {
            wchar_t text[128]; swprintf_s(text, L"Estimated accumulated snow: %.1f surface units", SnowDepth());
            MessageBoxW(control, text, L"Taskbar snow depth", MB_OK | MB_ICONINFORMATION);
        }
        else if (id == 626) UndoSnow();
        else if (id == 627) RedoSnow();
        else if (id >= 500 && id < 504) realismLevel = id - 500;
        else if (id >= 600 && id < 604) weatherPreset = id - 600;
        else if (id >= 700 && id < 704) weatherMode = (WeatherMode)(id - 700);
        else if (id == 610) reduceMotion = !reduceMotion;
        else if (id == 611) gpuParticles = !gpuParticles;
        else if (id == 612) photoMode = !photoMode;
        else if (id == 613) Screenshot();
        else if (id == 614) ToggleRecording();
        else if (id == 615) PlayReplay();
        else if (id == 400) blizzardLeft = 30;
        else if (id == 401) { randomBlizzards = !randomBlizzards; nextBlizzard = 20 + Rnd() * 40; }
        else if (id == 402) paused = !paused;
        else if (id == 403) Clear();
        else if (id == 404) DestroyWindow(control);
    }
};

static App* app = nullptr;

static void SafeTick()
{
    static bool failed = false;
    if (failed) return;
    try { app->Tick(); }
    catch (const std::exception& e)
    {
        failed = true;
        MessageBoxA(nullptr, e.what(), "Taskbar snow", MB_ICONERROR);
        DestroyWindow(app->control);
    }
}

static LRESULT CALLBACK ControlProc(HWND h, UINT msg, WPARAM w, LPARAM l)
{
    static const UINT taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    if (app && app->control == h)
    {
        if (msg == taskbarCreated) { app->AddTray(false); return 0; }
        switch (msg)
        {
        case WM_TRAY: if (LOWORD(l) == WM_RBUTTONUP || LOWORD(l) == WM_LBUTTONUP) app->ShowMenu(); return 0;
        case WM_DISPLAYCHANGE: case WM_DPICHANGED: app->layoutDirty = true; return 0;
        case WM_HOTKEY: if (w == 1) app->ShowMenu(); else DestroyWindow(h); return 0;
        case WM_ENTERMENULOOP: SetTimer(h, 1, 15, nullptr); return 0;   // keep snowing while the menu is open
        case WM_EXITMENULOOP: KillTimer(h, 1); return 0;
        case WM_TIMER: SafeTick(); return 0;
        case WM_DESTROY:
        {
            app->SaveSettings();
            NOTIFYICONDATAW n = app->TrayData();
            Shell_NotifyIconW(NIM_DELETE, &n);
            PostQuitMessage(0);
            return 0;
        }
        }
    }
    return DefWindowProcW(h, msg, w, l);
}

static LRESULT CALLBACK OverlayProc(HWND h, UINT msg, WPARAM w, LPARAM l)
{
    if (msg == WM_NCHITTEST) return HTTRANSPARENT;
    return DefWindowProcW(h, msg, w, l);
}

static LRESULT CALLBACK GripProc(HWND h, UINT msg, WPARAM w, LPARAM l)
{
    Ball* b = (Ball*)GetWindowLongPtrW(h, GWLP_USERDATA);
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    if (msg == WM_SETCURSOR) { SetCursor(LoadCursor(nullptr, IDC_HAND)); return TRUE; }
    if (b && app)
    {
        if (msg == WM_LBUTTONDOWN) { app->Grab(b); return 0; }
        if (msg == WM_RBUTTONUP) { app->Break(b, nullptr); return 0; }
    }
    return DefWindowProcW(h, msg, w, l);
}

// writes TaskbarSnow.dmp next to the exe; open it in Visual Studio to see where it crashed
static LONG WINAPI WriteDump(EXCEPTION_POINTERS* info)
{
    wchar_t path[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, path, MAX_PATH - 5);
    wcscat_s(path, L".dmp");
    HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE)
    {
        MINIDUMP_EXCEPTION_INFORMATION mei = { GetCurrentThreadId(), info, FALSE };
        MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), file, MiniDumpNormal, &mei, nullptr, nullptr);
        CloseHandle(file);
    }
    return EXCEPTION_EXECUTE_HANDLER;
}

static void Register(const wchar_t* name, WNDPROC proc, HBRUSH brush)
{
    WNDCLASSW c = {};
    c.lpfnWndProc = proc; c.hInstance = GetModuleHandleW(nullptr); c.lpszClassName = name;
    c.hbrBackground = brush; c.hCursor = LoadCursor(nullptr, IDC_ARROW);
    RegisterClassW(&c);
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int)
{
    SetUnhandledExceptionFilter(WriteDump);
    SetProcessDPIAware();

    // close any older copy that is still running
    if (HWND old = FindWindowW(ControlClass, nullptr))
    {
        DWORD pid = 0;
        GetWindowThreadProcessId(old, &pid);
        HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, pid);
        PostMessageW(old, WM_CLOSE, 0, 0);
        if (process) { WaitForSingleObject(process, 3000); CloseHandle(process); }
    }

    Register(ControlClass, ControlProc, nullptr);
    Register(OverlayClass, OverlayProc, nullptr);
    Register(GripClass, GripProc, (HBRUSH)GetStockObject(BLACK_BRUSH));

    static App theApp;
    try
    {
        theApp.control = CreateWindowExW(0, ControlClass, L"Taskbar snow", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, instance, nullptr);
        theApp.Init();
    }
    catch (const std::exception& e)
    {
        MessageBoxA(nullptr, e.what(), "Taskbar snow could not start", MB_ICONERROR);
        return 1;
    }
    app = &theApp;
    app->AddTray(true);
    RegisterHotKey(app->control, 1, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 'S');
    RegisterHotKey(app->control, 2, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 'Q');

    MSG msg = {};
    while (msg.message != WM_QUIT)
    {
        // paced by the monitor's refresh; idles when hidden
        DWORD count = app->hidden ? 0 : 1;
        HANDLE wait = app->gfx.waitable;
        DWORD result = MsgWaitForMultipleObjects(count, &wait, FALSE, 100, QS_ALLINPUT);
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
        {
            if (msg.message == WM_QUIT) break;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (msg.message != WM_QUIT && (app->hidden || result == WAIT_TIMEOUT || (count && result == WAIT_OBJECT_0)))
            SafeTick();
    }
    app->gfx.Release();
    return 0;
}
