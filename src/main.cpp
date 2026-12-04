#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <d3d11.h>
#include <dxgi1_3.h>
#include <d3dcompiler.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <winrt/Windows.Foundation.Metadata.h>
#include <wrl/client.h>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>
#include <cwchar>
#include <stdexcept>
#include <fstream>
#include <filesystem>
#include <cmath>
#include <memory>
using Microsoft::WRL::ComPtr;
using namespace winrt;
using namespace winrt::Windows::Graphics::Capture;
using namespace winrt::Windows::Graphics::DirectX;
using namespace winrt::Windows::Graphics::DirectX::Direct3D11;
using Clock=std::chrono::steady_clock;
namespace {
constexpr UINT Toggle=1, Quit=2, Less=3, More=4, Quality=5;
constexpr UINT TrayMsg=WM_APP+10, TrayID=1;
HWND overlay=nullptr, control=nullptr;
bool quit=false, enabled=false, resetHistory=true, quality=false;
int angle=180;
UINT refreshHz=60;
// Newer Windows capture sessions can otherwise throttle high-refresh displays.
template<class T> auto fastCapture(T const& s,int) -> decltype(s.MinUpdateInterval(winrt::Windows::Foundation::TimeSpan{0}),bool()) {
 if(!winrt::Windows::Foundation::Metadata::ApiInformation::IsPropertyPresent(L"Windows.Graphics.Capture.GraphicsCaptureSession",L"MinUpdateInterval"))return false;
 try{s.MinUpdateInterval(winrt::Windows::Foundation::TimeSpan{0});return true;}catch(...){return false;}
}
template<class T> bool fastCapture(T const&,long){return false;}
NOTIFYICONDATAW tray{};
std::wstring status=L"VectorBlur — выключен";
std::filesystem::path folder;
void log(std::wstring const& s) {std::ofstream f(folder/L"VectorBlur.log",std::ios::app);f<<winrt::to_string(std::wstring_view(s))<<'\n';}
void tip(std::wstring const& s) {status=s; if(tray.hWnd){ wcsncpy_s(tray.szTip,s.c_str(),_TRUNCATE);Shell_NotifyIconW(NIM_MODIFY,&tray);}}
void setEnabled(bool v){enabled=v; resetHistory=true; if(!v&&overlay)ShowWindow(overlay,SW_HIDE);tip(v?L"VectorBlur — включен, угол "+std::to_wstring(angle):L"VectorBlur — выключен");}
void action(UINT id){
 switch(id){case Toggle:setEnabled(!enabled);break;case Quit:quit=true;break;
 case Less:angle=std::max(0,angle-30);break;case More:angle=std::min(360,angle+30);break;
 case Quality:quality=!quality;break;}
 if(id==Less||id==More||id==Quality)tip((enabled?L"VectorBlur — ":L"VectorBlur (выкл.) — ")+std::to_wstring(angle)+(quality?L"°, высокое качество":L"°, быстрый режим"));
}
LRESULT CALLBACK Wnd(HWND h,UINT m,WPARAM w,LPARAM l){
 if(m==WM_HOTKEY){action(UINT(w));return 0;}
 if(m==WM_DISPLAYCHANGE){setEnabled(false);quit=true;return 0;}
 if(m==WM_NCHITTEST && h==overlay)return HTTRANSPARENT;
 if(m==WM_MOUSEACTIVATE && h==overlay){setEnabled(false);return MA_NOACTIVATEANDEAT;}
 if(h==overlay && ((m>=WM_MOUSEFIRST && m<=WM_MOUSELAST && m!=WM_MOUSEMOVE)||m==WM_POINTERDOWN||m==WM_SETFOCUS)){setEnabled(false);return 0;}
 if(m==WM_ERASEBKGND && h==overlay)return 1;
 if(m==WM_CLOSE){quit=true;return 0;}
 if(m==TrayMsg){
  if(LOWORD(l)==WM_LBUTTONDBLCLK){action(Toggle);return 0;}
  if(LOWORD(l)==WM_RBUTTONUP){POINT p;GetCursorPos(&p);HMENU menu=CreatePopupMenu();
   AppendMenuW(menu,MF_STRING,Toggle,enabled?L"Выключить эффект":L"Включить эффект");
   AppendMenuW(menu,MF_STRING|MF_GRAYED,0,(L"Угол затвора: "+std::to_wstring(angle)+L"°").c_str());
   AppendMenuW(menu,MF_STRING,Less,L"Слабее (Ctrl+Alt+-)");AppendMenuW(menu,MF_STRING,More,L"Сильнее (Ctrl+Alt+=)");
   AppendMenuW(menu,MF_STRING,Quality,quality?L"Качество: высокое":L"Качество: лёгкое");
   AppendMenuW(menu,MF_SEPARATOR,0,nullptr);AppendMenuW(menu,MF_STRING,Quit,L"Выход");
   SetForegroundWindow(h);UINT cmd=TrackPopupMenu(menu,TPM_RETURNCMD|TPM_RIGHTBUTTON|TPM_NONOTIFY,p.x,p.y,0,h,nullptr);
   DestroyMenu(menu);if(cmd)action(cmd);PostMessageW(h,WM_NULL,0,0);return 0;}
 }
 return DefWindowProcW(h,m,w,l);
}
struct alignas(16) Params{UINT w,h,lw,lh,gw,gh;float shutter,radius,frameScale;UINT taps,history,pad;UINT cw,ch,cgw,cgh;};
static_assert(sizeof(Params)==64);
struct Tex{ComPtr<ID3D11Texture2D> t;ComPtr<ID3D11ShaderResourceView> srv;ComPtr<ID3D11UnorderedAccessView> uav;};
struct Engine{
 ComPtr<ID3D11Device> dev;ComPtr<ID3D11DeviceContext> ctx;ComPtr<IDXGISwapChain1> swap;HANDLE frameReady=nullptr;ComPtr<ID3D11RenderTargetView> rtv;
 ComPtr<ID3D11ComputeShader> down,pyramid,coarse,estimate;ComPtr<ID3D11VertexShader> vs;ComPtr<ID3D11PixelShader> ps;
 ComPtr<ID3D11Buffer> cb;ComPtr<ID3D11SamplerState> sampler;
 Tex current,gray[2],coarseLuma[2],coarseFlow,flow;UINT w=0,h=0,lw=0,lh=0,gw=0,gh=0,cw=0,ch=0,cgw=0,cgh=0;int slot=0;bool valid=false;
 IDirect3DDevice rt{nullptr};GraphicsCaptureItem item{nullptr};Direct3D11CaptureFramePool pool{nullptr};GraphicsCaptureSession session{nullptr};
 Clock::time_point last{},statsStart{};int64_t lastStamp=0;
 std::shared_ptr<void> arrival;winrt::event_token arrivalToken{};bool subscribed=false,waitingForPresent=false,readyCredit=false;
 unsigned captured=0,presented=0,discarded=0,busy=0;double cpuMs=0;
 void report(){auto now=Clock::now();double seconds=std::chrono::duration<double>(now-statsStart).count();if(!session||seconds<2.0)return;
  auto cap=unsigned(captured/seconds+.5),out=unsigned(presented/seconds+.5);
  auto info=L"Capture "+std::to_wstring(cap)+L" fps; Present "+std::to_wstring(out)+L" fps; display "+std::to_wstring(refreshHz)+L" Hz; stale "+std::to_wstring(discarded)+L"; busy "+std::to_wstring(busy)+L"; CPU submit avg "+std::to_wstring(cpuMs/std::max(1u,presented))+L" ms";
  log(info);tip(L"VectorBlur | Захват "+std::to_wstring(cap)+L" / вывод "+std::to_wstring(out)+L" FPS | "+std::to_wstring(angle)+L"°");statsStart=now;captured=presented=discarded=busy=0;cpuMs=0;
 }
 void waitForWork(){HANDLE h=nullptr;bool waiting=waitingForPresent&&frameReady;if(enabled&&angle>0){if(waiting)h=frameReady;else if(arrival)h=arrival.get();}
  DWORD result=MsgWaitForMultipleObjectsEx(h?1:0,h?&h:nullptr,h?100:50,QS_ALLINPUT,MWMO_INPUTAVAILABLE);
  if(waiting&&h&&result==WAIT_OBJECT_0){readyCredit=true;waitingForPresent=false;}
 }
 ComPtr<ID3DBlob> compile(char const* entry,char const* target){
  ComPtr<ID3DBlob>b,e;auto hr=D3DCompileFromFile((folder/L"blur.hlsl").c_str(),nullptr,D3D_COMPILE_STANDARD_FILE_INCLUDE,entry,target,D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&b,&e);
  if(FAILED(hr)){if(e){std::ofstream f(folder/L"shader-error.txt");f.write((char*)e->GetBufferPointer(),e->GetBufferSize());}check_hresult(hr);}return b;
 }
 Tex texture(UINT x,UINT y,DXGI_FORMAT format,bool uav){Tex t;D3D11_TEXTURE2D_DESC d{};d.Width=x;d.Height=y;d.MipLevels=d.ArraySize=1;d.Format=format;d.SampleDesc.Count=1;d.Usage=D3D11_USAGE_DEFAULT;d.BindFlags=D3D11_BIND_SHADER_RESOURCE|(uav?D3D11_BIND_UNORDERED_ACCESS:0);check_hresult(dev->CreateTexture2D(&d,nullptr,&t.t));check_hresult(dev->CreateShaderResourceView(t.t.Get(),nullptr,&t.srv));if(uav)check_hresult(dev->CreateUnorderedAccessView(t.t.Get(),nullptr,&t.uav));return t;}
 void init(HMONITOR monitor,RECT rect){
  D3D_FEATURE_LEVEL level{};check_hresult(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT,nullptr,0,D3D11_SDK_VERSION,&dev,&level,&ctx));
  if(level<D3D_FEATURE_LEVEL_11_0)throw std::runtime_error("Direct3D feature level 11 required");
  auto interop=get_activation_factory<GraphicsCaptureItem,IGraphicsCaptureItemInterop>();
  check_hresult(interop->CreateForMonitor(monitor,guid_of<GraphicsCaptureItem>(),put_abi(item)));
  MONITORINFOEXW mi{};mi.cbSize=sizeof(mi);DEVMODEW mode{};mode.dmSize=sizeof(mode);if(GetMonitorInfoW(monitor,reinterpret_cast<MONITORINFO*>(&mi))&&EnumDisplaySettingsW(mi.szDevice,ENUM_CURRENT_SETTINGS,&mode)&&mode.dmDisplayFrequency>1)refreshHz=mode.dmDisplayFrequency;
  w=item.Size().Width;h=item.Size().Height;if(!w||!h||w!=UINT(rect.right-rect.left)||h!=UINT(rect.bottom-rect.top))throw std::runtime_error("Monitor dimensions changed");
  lw=(w+3)/4;lh=(h+3)/4;gw=(w+15)/16;gh=(h+15)/16;cw=(lw+3)/4;ch=(lh+3)/4;cgw=(gw+1)/2;cgh=(gh+1)/2;
  ComPtr<IDXGIDevice> dx;check_hresult(dev.As(&dx));ComPtr<IDXGIAdapter> ad;check_hresult(dx->GetAdapter(&ad));ComPtr<IDXGIFactory2> f;check_hresult(ad->GetParent(IID_PPV_ARGS(&f)));
  DXGI_SWAP_CHAIN_DESC1 sd{};sd.Width=w;sd.Height=h;sd.Format=DXGI_FORMAT_B8G8R8A8_UNORM;sd.SampleDesc.Count=1;sd.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT;sd.BufferCount=2;sd.SwapEffect=DXGI_SWAP_EFFECT_FLIP_DISCARD;sd.AlphaMode=DXGI_ALPHA_MODE_IGNORE;sd.Flags=DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
  check_hresult(f->CreateSwapChainForHwnd(dev.Get(),overlay,&sd,nullptr,nullptr,&swap));f->MakeWindowAssociation(overlay,DXGI_MWA_NO_ALT_ENTER);
  ComPtr<IDXGISwapChain2> swap2;check_hresult(swap.As(&swap2));check_hresult(swap2->SetMaximumFrameLatency(1));frameReady=swap2->GetFrameLatencyWaitableObject();
  ComPtr<IDXGIDevice1> dx1;if(SUCCEEDED(dx.As(&dx1)))dx1->SetMaximumFrameLatency(1);
  ComPtr<ID3D11Texture2D> back;check_hresult(swap->GetBuffer(0,IID_PPV_ARGS(&back)));check_hresult(dev->CreateRenderTargetView(back.Get(),nullptr,&rtv));
  auto a=compile("Downsample","cs_5_0");check_hresult(dev->CreateComputeShader(a->GetBufferPointer(),a->GetBufferSize(),nullptr,&down));
  a=compile("Pyramid","cs_5_0");check_hresult(dev->CreateComputeShader(a->GetBufferPointer(),a->GetBufferSize(),nullptr,&pyramid));
  a=compile("Coarse","cs_5_0");check_hresult(dev->CreateComputeShader(a->GetBufferPointer(),a->GetBufferSize(),nullptr,&coarse));
  a=compile("Estimate","cs_5_0");check_hresult(dev->CreateComputeShader(a->GetBufferPointer(),a->GetBufferSize(),nullptr,&estimate));
  a=compile("Fullscreen","vs_5_0");check_hresult(dev->CreateVertexShader(a->GetBufferPointer(),a->GetBufferSize(),nullptr,&vs));
  a=compile("Composite","ps_5_0");check_hresult(dev->CreatePixelShader(a->GetBufferPointer(),a->GetBufferSize(),nullptr,&ps));
  D3D11_BUFFER_DESC b{};b.ByteWidth=sizeof(Params);b.Usage=D3D11_USAGE_DEFAULT;b.BindFlags=D3D11_BIND_CONSTANT_BUFFER;check_hresult(dev->CreateBuffer(&b,nullptr,&cb));
  D3D11_SAMPLER_DESC s{};s.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;s.AddressU=s.AddressV=s.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;s.MaxAnisotropy=1;s.MaxLOD=D3D11_FLOAT32_MAX;s.ComparisonFunc=D3D11_COMPARISON_NEVER;check_hresult(dev->CreateSamplerState(&s,&sampler));
  current=texture(w,h,DXGI_FORMAT_B8G8R8A8_UNORM,false);gray[0]=texture(lw,lh,DXGI_FORMAT_R32_FLOAT,true);gray[1]=texture(lw,lh,DXGI_FORMAT_R32_FLOAT,true);flow=texture(gw,gh,DXGI_FORMAT_R32G32B32A32_FLOAT,true);coarseLuma[0]=texture(cw,ch,DXGI_FORMAT_R32_FLOAT,true);coarseLuma[1]=texture(cw,ch,DXGI_FORMAT_R32_FLOAT,true);coarseFlow=texture(cgw,cgh,DXGI_FORMAT_R32G32B32A32_FLOAT,true);
  com_ptr<::IInspectable> obj;check_hresult(CreateDirect3D11DeviceFromDXGIDevice(dx.Get(),obj.put()));rt=obj.as<IDirect3DDevice>();
 }
 void startCapture(){
  if(session)return;valid=false;lastStamp=0;
  pool=Direct3D11CaptureFramePool::CreateFreeThreaded(rt,DirectXPixelFormat::B8G8R8A8UIntNormalized,2,item.Size());session=pool.CreateCaptureSession(item);
  // Capture API retains the OS indicator and respects protected content.
  if(winrt::Windows::Foundation::Metadata::ApiInformation::IsPropertyPresent(L"Windows.Graphics.Capture.GraphicsCaptureSession",L"IsCursorCaptureEnabled")) session.IsCursorCaptureEnabled(false);
  bool fast=fastCapture(session,0);log(L"Display "+std::to_wstring(w)+L"x"+std::to_wstring(h)+L" @ "+std::to_wstring(refreshHz)+L" Hz; unrestricted WGC interval: "+(fast?L"yes":L"unavailable"));
  arrival=std::shared_ptr<void>(CreateEventW(nullptr,FALSE,FALSE,nullptr),[](void* h){if(h)CloseHandle(h);});if(!arrival)throw std::runtime_error("Capture notification event failed");
  auto signal=arrival;arrivalToken=pool.FrameArrived([signal](auto const&,auto const&){SetEvent(signal.get());});subscribed=true;
  session.StartCapture();last=statsStart=Clock::now();captured=presented=discarded=busy=0;cpuMs=0;waitingForPresent=false;readyCredit=false;
 }
 void stopCapture(){if(pool&&subscribed){pool.FrameArrived(arrivalToken);subscribed=false;}if(session){session.Close();session=nullptr;}if(pool){pool.Close();pool=nullptr;}arrival.reset();waitingForPresent=false;readyCredit=false;valid=false;lastStamp=0;}
 void stop(){stopCapture();if(ctx){ctx->ClearState();ctx->Flush();}if(frameReady){CloseHandle(frameReady);frameReady=nullptr;}}
 void frame(){
  if(!enabled || angle==0){if(session)stopCapture();if(IsWindowVisible(overlay))ShowWindow(overlay,SW_HIDE);return;}
  if(!session)startCapture();
  if(resetHistory){valid=false;lastStamp=0;resetHistory=false;}
  report();
  // Wait for the swapchain before consuming a captured frame. Keep the readiness credit if the capture queue is empty.
  if(frameReady && IsWindowVisible(overlay) && !readyCredit){if(WaitForSingleObject(frameReady,0)!=WAIT_OBJECT_0){waitingForPresent=true;return;}readyCredit=true;}waitingForPresent=false;
  // Drain queue to latest frame only; never build a backlog of old frames.
  auto fr=pool.TryGetNextFrame();if(!fr){if(Clock::now()-last>std::chrono::milliseconds(200)){ShowWindow(overlay,SW_HIDE);valid=false;lastStamp=0;}return;}
  ++captured;for(int n=0;n<3;n++){auto next=pool.TryGetNextFrame();if(!next)break;fr.Close();fr=next;++captured;++discarded;}
  last=Clock::now();auto workStart=last;
  if(!enabled || angle==0){fr.Close();ShowWindow(overlay,SW_HIDE);valid=false;lastStamp=0;return;}
  if(fr.ContentSize().Width!=int(w)||fr.ContentSize().Height!=int(h)){fr.Close();setEnabled(false);quit=true;return;}
  auto surface=fr.Surface();auto access=surface.as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();ComPtr<ID3D11Texture2D> source;check_hresult(access->GetInterface(IID_PPV_ARGS(&source)));
  D3D11_TEXTURE2D_DESC td{};source->GetDesc(&td);if(td.Width!=w||td.Height!=h){fr.Close();setEnabled(false);quit=true;return;}
  int64_t stamp=fr.SystemRelativeTime().count();float dt=lastStamp?float(stamp-lastStamp)/10000000.f:1.f/60;lastStamp=stamp;
  bool useHistory=valid&&dt>0.001f&&dt<0.12f;
  ctx->CopyResource(current.t.Get(),source.Get());fr.Close();
  Params p{w,h,lw,lh,gw,gh,float(angle)/360.f,quality?36.f:24.f, std::min(1.0f,(1.0f/float(refreshHz))/std::max(dt,.001f)),quality?9u:5u,useHistory?1u:0u,0,cw,ch,cgw,cgh};
  ctx->UpdateSubresource(cb.Get(),0,nullptr,&p,0,0);
  ID3D11Buffer* c=cb.Get();ctx->CSSetConstantBuffers(0,1,&c);ctx->PSSetConstantBuffers(0,1,&c);
  ID3D11ShaderResourceView* ns[7]={};ID3D11UnorderedAccessView* nu[2]={};
  ID3D11ShaderResourceView* a[]={current.srv.Get()};ID3D11UnorderedAccessView* u[]={gray[slot].uav.Get()};
  ctx->CSSetShader(down.Get(),nullptr,0);ctx->CSSetShaderResources(0,1,a);ctx->CSSetUnorderedAccessViews(0,1,u,nullptr);ctx->Dispatch((lw+7)/8,(lh+7)/8,1);ctx->CSSetUnorderedAccessViews(0,2,nu,nullptr);ctx->CSSetShaderResources(0,7,ns);
  ID3D11ShaderResourceView* l[]={gray[slot].srv.Get()};ID3D11UnorderedAccessView* pu[]={coarseLuma[slot].uav.Get()};
  ctx->CSSetShader(pyramid.Get(),nullptr,0);ctx->CSSetShaderResources(1,1,l);ctx->CSSetUnorderedAccessViews(0,1,pu,nullptr);ctx->Dispatch((cw+7)/8,(ch+7)/8,1);ctx->CSSetUnorderedAccessViews(0,2,nu,nullptr);ctx->CSSetShaderResources(0,7,ns);
  ID3D11ShaderResourceView* cs[]={coarseLuma[slot].srv.Get(),coarseLuma[1-slot].srv.Get()};ID3D11UnorderedAccessView* cu[]={nullptr,coarseFlow.uav.Get()};
  ctx->CSSetShader(coarse.Get(),nullptr,0);ctx->CSSetShaderResources(4,2,cs);ctx->CSSetUnorderedAccessViews(0,2,cu,nullptr);ctx->Dispatch((cgw+7)/8,(cgh+7)/8,1);ctx->CSSetUnorderedAccessViews(0,2,nu,nullptr);ctx->CSSetShaderResources(0,7,ns);
  ID3D11ShaderResourceView* g[]={nullptr,gray[slot].srv.Get(),gray[1-slot].srv.Get(),nullptr,nullptr,nullptr,coarseFlow.srv.Get()};ID3D11UnorderedAccessView* m[]={nullptr,flow.uav.Get()};
  ctx->CSSetShader(estimate.Get(),nullptr,0);ctx->CSSetShaderResources(0,7,g);ctx->CSSetUnorderedAccessViews(0,2,m,nullptr);ctx->Dispatch((gw+7)/8,(gh+7)/8,1);ctx->CSSetUnorderedAccessViews(0,2,nu,nullptr);ctx->CSSetShaderResources(0,7,ns);
  slot=1-slot;valid=true;
  D3D11_VIEWPORT vp{0,0,float(w),float(h),0,1};ctx->RSSetViewports(1,&vp);ID3D11RenderTargetView* target=rtv.Get();ctx->OMSetRenderTargets(1,&target,nullptr);ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  ctx->VSSetShader(vs.Get(),nullptr,0);ctx->PSSetShader(ps.Get(),nullptr,0);ID3D11SamplerState* sm=sampler.Get();ctx->PSSetSamplers(0,1,&sm);ID3D11ShaderResourceView* views[]={current.srv.Get(),nullptr,nullptr,flow.srv.Get()};ctx->PSSetShaderResources(0,4,views);ctx->Draw(3,0);ctx->PSSetShaderResources(0,4,ns);ctx->OMSetRenderTargets(0,nullptr,nullptr);
  auto hr=swap->Present(0,DXGI_PRESENT_DO_NOT_WAIT);readyCredit=false;if(hr==DXGI_ERROR_WAS_STILL_DRAWING){++busy;return;}check_hresult(hr);++presented;cpuMs+=std::chrono::duration<double,std::milli>(Clock::now()-workStart).count();
  if(!IsWindowVisible(overlay)){
   constexpr LONG_PTR required=WS_EX_LAYERED|WS_EX_TRANSPARENT|WS_EX_NOACTIVATE;
   if((GetWindowLongPtrW(overlay,GWL_EXSTYLE)&required)!=required){setEnabled(false);log(L"Click-through flags missing; overlay disabled.");return;}
   if(!SetWindowPos(overlay,HWND_TOPMOST,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE|SWP_SHOWWINDOW)){setEnabled(false);log(L"Overlay presentation failed.");}
  }
 }
};
}
int WINAPI wWinMain(HINSTANCE instance,HINSTANCE,PWSTR,int){
 wchar_t exe[32768]{};GetModuleFileNameW(nullptr,exe,32768);folder=std::filesystem::path(exe).parent_path();
 int rc=0;bool trayAdded=false;Engine engine;
 try{
  init_apartment(apartment_type::multi_threaded);SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  if(!GraphicsCaptureSession::IsSupported())throw std::runtime_error("Windows Graphics Capture unavailable");
  WNDCLASSW cls{};cls.hInstance=instance;cls.lpfnWndProc=Wnd;cls.lpszClassName=L"VectorBlurWindow";cls.hCursor=LoadCursor(nullptr,IDC_ARROW);RegisterClassW(&cls);
  control=CreateWindowExW(WS_EX_TOOLWINDOW,cls.lpszClassName,L"VectorBlur controls",WS_POPUP,0,0,1,1,nullptr,nullptr,instance,nullptr);
  POINT pt{0,0};auto monitor=MonitorFromPoint(pt,MONITOR_DEFAULTTOPRIMARY);MONITORINFO mi{sizeof(mi)};GetMonitorInfoW(monitor,&mi);RECT r=mi.rcMonitor;
  overlay=CreateWindowExW(WS_EX_TOPMOST|WS_EX_LAYERED|WS_EX_TRANSPARENT|WS_EX_NOACTIVATE|WS_EX_TOOLWINDOW,cls.lpszClassName,L"VectorBlur overlay",WS_POPUP,r.left,r.top,r.right-r.left,r.bottom-r.top,nullptr,nullptr,instance,nullptr);
  if(!overlay||!control)throw std::runtime_error("Window creation failed");
  // Layered + transparent is required for cross-process mouse passthrough.
  if(!SetLayeredWindowAttributes(overlay,0,255,LWA_ALPHA))throw std::runtime_error("Cannot initialize click-through overlay");
  // Avoid recursive capture of our own preview. Fail closed if unavailable.
  if(!SetWindowDisplayAffinity(overlay,WDA_EXCLUDEFROMCAPTURE))throw std::runtime_error("Overlay exclusion unavailable; effect not started");DWORD affinity=0;if(!GetWindowDisplayAffinity(overlay,&affinity)||affinity!=WDA_EXCLUDEFROMCAPTURE)throw std::runtime_error("Overlay exclusion not confirmed");
  if(!RegisterHotKey(control,Toggle,MOD_CONTROL|MOD_ALT|MOD_NOREPEAT,VK_F9)||!RegisterHotKey(control,Quit,MOD_CONTROL|MOD_ALT|MOD_NOREPEAT,VK_F10))throw std::runtime_error("Emergency hotkeys unavailable; effect not started");
  RegisterHotKey(control,Less,MOD_CONTROL|MOD_ALT|MOD_NOREPEAT,VK_OEM_MINUS);RegisterHotKey(control,More,MOD_CONTROL|MOD_ALT|MOD_NOREPEAT,VK_OEM_PLUS);
  tray.cbSize=sizeof(tray);tray.hWnd=control;tray.uID=TrayID;tray.uFlags=NIF_MESSAGE|NIF_ICON|NIF_TIP;tray.uCallbackMessage=TrayMsg;tray.hIcon=LoadIconW(nullptr,IDI_APPLICATION);wcsncpy_s(tray.szTip,L"VectorBlur — выключен",_TRUNCATE);trayAdded=Shell_NotifyIconW(NIM_ADD,&tray)!=FALSE;
  engine.init(monitor,r);log(L"Initialized; disabled until Ctrl+Alt+F9. Ctrl+Alt+F10 exits.");
  // Initial status is OFF. No startup registration or injection.
  while(!quit){MSG msg{};while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)){if(msg.message==WM_QUIT)quit=true;TranslateMessage(&msg);DispatchMessageW(&msg);}if(quit)break;engine.frame();engine.waitForWork();}
 }catch(hresult_error const& e){if(overlay)ShowWindow(overlay,SW_HIDE);log(e.message().c_str());MessageBoxW(nullptr,e.message().c_str(),L"VectorBlur — ошибка DirectX/Windows",MB_ICONERROR);rc=1;}
 catch(std::exception const& e){if(overlay)ShowWindow(overlay,SW_HIDE);std::string a=e.what();std::wstring s(a.begin(),a.end());log(s);MessageBoxW(nullptr,s.c_str(),L"VectorBlur",MB_ICONERROR);rc=1;}
 try{engine.stop();}catch(...){}if(trayAdded)Shell_NotifyIconW(NIM_DELETE,&tray);if(control){for(UINT i=1;i<=5;i++)UnregisterHotKey(control,i);DestroyWindow(control);}if(overlay)DestroyWindow(overlay);return rc;
}
