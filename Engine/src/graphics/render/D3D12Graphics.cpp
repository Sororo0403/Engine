#include "graphics/render/D3D12Graphics.h"
#include "core/Logger.h"
#include "graphics/render/D3D12Helpers.h"
#include "platform/windows/StringConversion.h"

#include <algorithm>
#include <d3d12sdklayers.h>
#include <format>

namespace {
bool HasValidRenderTarget(HWND hwnd, int width, int height) {
	return hwnd && width > 0 && height > 0;
}
} // namespace

bool D3D12Graphics::Initialize(HWND hwnd, int width, int height,
                               bool verticalSync) {
	if (!HasValidRenderTarget(hwnd, width, height) || factory_ || device_ ||
	    commandQueue_ || swapChain_) {
		Logger::Error(
		    std::format("D3D12Graphics::Initialize: "
		                "引数が無効、または初期化済みです。サイズ={}x{}",
		                width, height));
		return false;
	}

	verticalSync_ = verticalSync;
	EnableDebugLayer();

	if (!CreateFactory() || !CreateDevice() || !CreateCommandQueue() ||
	    !CreateSwapChain(hwnd, width, height) || !CreateRenderTargets() ||
	    !CreateDepthBuffer(width, height) || !CreateCommandObjects() ||
	    !CreateSynchronizationObjects()) {
		Finalize();
		return false;
	}

	UpdateViewport(width, height);
	constantBuffers_.device_ = device_.Get();

	Logger::Info(
	    std::format("D3D12の描画基盤を初期化しました。{}x{}、バッファ数={}",
	                width, height, kBufferCount));
	return true;
}

bool D3D12Graphics::PrepareFrame() {
	const UINT next = (frameIndex_ + 1) % kFramesInFlight;
	auto &frame = frames_[next];
	if (frame.fence && !WaitForFence(frame.fence))
		return false;

	frame.resources.clear();
	frame.owners.clear();
	// このフレーム枠のGPU参照が終了した後にだけ定数バッファ領域を回収する。
	constantBuffers_.BeginFrame(next);
	frameIndex_ = next;
	return true;
}

void D3D12Graphics::RetainForFrame(IUnknown *resource) {
	if (resource)
		frames_[frameIndex_].resources.emplace_back(resource);
}

void D3D12Graphics::RetainForFrame(std::shared_ptr<const void> resource) {
	if (resource)
		frames_[frameIndex_].owners.push_back(std::move(resource));
}

bool D3D12Graphics::BeginFrame(const float (&clearColor)[4]) {
	bufferIndex_ = swapChain_->GetCurrentBackBufferIndex();

	auto &frame = frames_[frameIndex_];
	commandList_ = frame.commands.Get();
	HRESULT hr = frame.allocator->Reset();

	if (FAILED(hr)) {
		Logger::Error(std::format(
		    "コマンドアロケーターのResetに失敗しました。HRESULT=0x{:08X}",
		    static_cast<unsigned long>(hr)));
		return false;
	}

	// コマンドの記録を開始する
	hr = commandList_->Reset(frame.allocator.Get(), nullptr);

	if (FAILED(hr)) {
		Logger::Error(
		    std::format("コマンドリストのResetに失敗しました。HRESULT=0x{:08X}",
		                static_cast<unsigned long>(hr)));
		return false;
	}

	// バックバッファを表示用から描画用に切り替える
	D3D12Helpers::TransitionResource(
	    commandList_, backBuffers_[bufferIndex_].Get(),
	    D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);

	// 今回使うRTVを取得する
	D3D12_CPU_DESCRIPTOR_HANDLE rtvHandle =
	    rtvHeap_->GetCPUDescriptorHandleForHeapStart();

	rtvHandle.ptr += static_cast<SIZE_T>(bufferIndex_) * rtvDescriptorSize_;

	commandList_->ClearRenderTargetView(rtvHandle, clearColor, 0, nullptr);

	// 描画先を設定する
	const D3D12_CPU_DESCRIPTOR_HANDLE dsvHandle =
	    dsvHeap_->GetCPUDescriptorHandleForHeapStart();

	// 前フレームの奥行きを消す
	commandList_->ClearDepthStencilView(dsvHandle, D3D12_CLEAR_FLAG_DEPTH, 1.0f,
	                                    0, 0, nullptr);

	// 色の描画先と、深度の書き込み先を設定する
	commandList_->OMSetRenderTargets(1, &rtvHandle, FALSE, &dsvHandle);

	commandList_->RSSetViewports(1, &viewport_);
	commandList_->RSSetScissorRects(1, &scissor_);

	return true;
}

bool D3D12Graphics::EndFrame() {
	// バックバッファを描画用から表示用に戻す
	D3D12Helpers::TransitionResource(
	    commandList_, backBuffers_[bufferIndex_].Get(),
	    D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);

	// 記録を終了する
	HRESULT hr = commandList_->Close();

	if (FAILED(hr)) {
		Logger::Error(std::format(
		    "フレームのコマンドリストを閉じられませんでした。HRESULT=0x{:08X}",
		    static_cast<unsigned long>(hr)));
		return false;
	}

	// GPUへ命令を送る
	ID3D12CommandList *lists[] = {commandList_};
	commandQueue_->ExecuteCommandLists(1, lists);

	// 描画した画像を表示する
	const HRESULT presentResult = swapChain_->Present(
	    verticalSync_ ? 1 : 0, swapChainFlags_ ? DXGI_PRESENT_ALLOW_TEARING : 0);

	if (FAILED(presentResult)) {
		Logger::Error(std::format(
		    "スワップチェーンのPresentに失敗しました。HRESULT=0x{:08X}",
		    static_cast<unsigned long>(presentResult)));
	}

	// 表示に失敗した場合も、送信済みのGPU処理にフェンスを付ける。
	const bool signaled = SignalGpu(frames_[frameIndex_].fence);
	commandList_ = nullptr;
	return SUCCEEDED(presentResult) && signaled;
}

bool D3D12Graphics::Resize(int width, int height) {
	if (!device_ || !swapChain_ || width <= 0 || height <= 0) {
		Logger::Error("Resize: 初期化状態、またはサイズが無効です。");
		return false;
	}

	// サイズが変わっていなければ何もしない
	if (scissor_.right == width && scissor_.bottom == height) {
		return true;
	}

	if (!WaitForGpu()) {
		return false;
	}

	// 古いバックバッファへの参照を解放する
	for (auto &buffer : backBuffers_) {
		buffer.Reset();
	}

	rtvHeap_.Reset();
	rtvDescriptorSize_ = 0;

	depthBuffer_.Reset();
	dsvHeap_.Reset();

	HRESULT hr = swapChain_->ResizeBuffers(
	    kBufferCount, static_cast<UINT>(width), static_cast<UINT>(height),
	    DXGI_FORMAT_UNKNOWN, swapChainFlags_);

	if (FAILED(hr)) {
		Logger::Error(
		    std::format("ResizeBuffersに失敗しました。{}x{}、HRESULT=0x{:08X}",
		                width, height, static_cast<unsigned long>(hr)));
		return false;
	}

	if (!CreateRenderTargets() || !CreateDepthBuffer(width, height)) {
		return false;
	}

	bufferIndex_ = swapChain_->GetCurrentBackBufferIndex();
	UpdateViewport(width, height);

	Logger::Info(
	    std::format("描画領域をリサイズしました。{}x{}", width, height));

	return true;
}

void D3D12Graphics::BindBackBuffer() {
	auto rtv = rtvHeap_->GetCPUDescriptorHandleForHeapStart();

	rtv.ptr += static_cast<SIZE_T>(bufferIndex_) * rtvDescriptorSize_;

	const auto dsv = dsvHeap_->GetCPUDescriptorHandleForHeapStart();

	commandList_->OMSetRenderTargets(1, &rtv, FALSE, &dsv);
	commandList_->RSSetViewports(1, &viewport_);
	commandList_->RSSetScissorRects(1, &scissor_);
}

void D3D12Graphics::Finalize() {
	if (device_ && commandQueue_ && fence_ && fenceEvent_) {
		WaitForGpu();
	}

	if (fenceEvent_) {
		CloseHandle(fenceEvent_);
		fenceEvent_ = nullptr;
	}

	fence_.Reset();
	fenceValue_ = 0;

	commandList_ = nullptr;
	std::ranges::generate(frames_, [] { return Frame{}; });
	frameIndex_ = kFramesInFlight - 1;

	for (auto &buffer : backBuffers_) {
		buffer.Reset();
	}

	rtvHeap_.Reset();
	rtvDescriptorSize_ = 0;

	depthBuffer_.Reset();
	dsvHeap_.Reset();

	swapChain_.Reset();
	commandQueue_.Reset();
	constantBuffers_.Finalize();
	device_.Reset();
	factory_.Reset();
}

ID3D12Device *D3D12Graphics::GetDevice() const {
	return device_.Get();
}

ID3D12GraphicsCommandList *D3D12Graphics::GetCommandList() const {
	return commandList_;
}

ID3D12CommandQueue *D3D12Graphics::GetCommandQueue() const {
	return commandQueue_.Get();
}

bool D3D12Graphics::CreateFactory() {
	HRESULT hr = CreateDXGIFactory2(0, IID_PPV_ARGS(factory_.GetAddressOf()));

	if (FAILED(hr)) {
		Logger::Error(
		    std::format("CreateDXGIFactory2に失敗しました。HRESULT=0x{:08X}",
		                static_cast<unsigned long>(hr)));
		return false;
	}

	return true;
}

bool D3D12Graphics::CreateDevice() {
	for (UINT index = 0;; ++index) {
		Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;

		// 高性能GPUを優先して候補を取得する
		HRESULT hr = factory_->EnumAdapterByGpuPreference(
		    index, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
		    IID_PPV_ARGS(adapter.GetAddressOf()));

		if (hr == DXGI_ERROR_NOT_FOUND) {
			break;
		}

		if (FAILED(hr)) {
			Logger::Error(std::format("EnumAdapterByGpuPreferenceに失敗しました"
			                          "。index={}、HRESULT=0x{:08X}",
			                          index, static_cast<unsigned long>(hr)));
			return false;
		}

		// GPUの情報を取得する
		DXGI_ADAPTER_DESC1 desc{};
		hr = adapter->GetDesc1(&desc);

		if (FAILED(hr)) {
			Logger::Warning(std::format("GPU情報を取得できないため候補をスキッ"
			                            "プします。index={}、HRESULT=0x{:08X}",
			                            index, static_cast<unsigned long>(hr)));
			continue;
		}

		// ソフトウェアアダプターは除外する
		if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) {
			continue;
		}

		// このGPUでデバイスの作成を試す
		hr = D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0,
		                       IID_PPV_ARGS(device_.GetAddressOf()));

		if (SUCCEEDED(hr)) {
			Logger::Info(std::format(
			    "GPUを選択しました: {} (Feature Level 11.0以上を要求)",
			    StringConversion::WideToUtf8(desc.Description)));
			return true;
		}

		Logger::Warning(
		    std::format("D3D12CreateDeviceに失敗したため、次のGPUを試します: "
		                "{} HRESULT=0x{:08X}",
		                StringConversion::WideToUtf8(desc.Description),
		                static_cast<unsigned long>(hr)));
	}

	Logger::Error("D3D12で使用できるハードウェアGPUが見つかりませんでした。");
	return false;
}

bool D3D12Graphics::CreateCommandQueue() {
	D3D12_COMMAND_QUEUE_DESC desc{};
	desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
	desc.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
	desc.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;

	HRESULT hr = device_->CreateCommandQueue(
	    &desc, IID_PPV_ARGS(commandQueue_.GetAddressOf()));

	if (FAILED(hr)) {
		Logger::Error(
		    std::format("CreateCommandQueueに失敗しました。HRESULT=0x{:08X}",
		                static_cast<unsigned long>(hr)));
		return false;
	}

	return true;
}

bool D3D12Graphics::CreateSwapChain(HWND hwnd, int width, int height) {
	BOOL allowTearing = FALSE;
	swapChainFlags_ = !verticalSync_ &&
	    SUCCEEDED(factory_->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING,
	                                            &allowTearing, sizeof(allowTearing))) &&
	    allowTearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;
	DXGI_SWAP_CHAIN_DESC1 desc{};
	desc.Flags = swapChainFlags_;
	desc.Width = static_cast<UINT>(width);
	desc.Height = static_cast<UINT>(height);
	desc.Format = GetRenderTargetFormat();
	desc.SampleDesc.Count = 1;
	desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
	desc.BufferCount = kBufferCount;
	desc.Scaling = DXGI_SCALING_STRETCH;
	desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
	desc.AlphaMode = DXGI_ALPHA_MODE_UNSPECIFIED;

	Microsoft::WRL::ComPtr<IDXGISwapChain1> swapChain;

	HRESULT hr = factory_->CreateSwapChainForHwnd(commandQueue_.Get(), hwnd,
	                                              &desc, nullptr, nullptr,
	                                              swapChain.GetAddressOf());

	if (FAILED(hr)) {
		Logger::Error(std::format(
		    "CreateSwapChainForHwndに失敗しました。HRESULT=0x{:08X}",
		    static_cast<unsigned long>(hr)));
		return false;
	}

	hr = factory_->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);

	if (FAILED(hr)) {
		Logger::Error(
		    std::format("MakeWindowAssociationに失敗しました。HRESULT=0x{:08X}",
		                static_cast<unsigned long>(hr)));
		return false;
	}

	// IDXGISwapChain3のインターフェースを取得する
	hr = swapChain.As(&swapChain_);

	if (FAILED(hr)) {
		Logger::Error(std::format(
		    "IDXGISwapChain3を取得できませんでした。HRESULT=0x{:08X}",
		    static_cast<unsigned long>(hr)));
		return false;
	}

	return true;
}

bool D3D12Graphics::CreateRenderTargets() {
	// RTVをバッファ枚数分格納できるヒープを作成する
	D3D12_DESCRIPTOR_HEAP_DESC desc{};
	desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
	desc.NumDescriptors = kBufferCount;
	desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;

	HRESULT hr = device_->CreateDescriptorHeap(
	    &desc, IID_PPV_ARGS(rtvHeap_.GetAddressOf()));

	if (FAILED(hr)) {
		Logger::Error(std::format(
		    "RTV用CreateDescriptorHeapに失敗しました。HRESULT=0x{:08X}",
		    static_cast<unsigned long>(hr)));
		return false;
	}

	rtvDescriptorSize_ = device_->GetDescriptorHandleIncrementSize(
	    D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

	// 最初のRTVの格納位置
	D3D12_CPU_DESCRIPTOR_HANDLE handle =
	    rtvHeap_->GetCPUDescriptorHandleForHeapStart();

	for (UINT index = 0; index < kBufferCount; ++index) {
		// スワップチェーンから画像を取得する
		hr = swapChain_->GetBuffer(
		    index, IID_PPV_ARGS(backBuffers_[index].GetAddressOf()));

		if (FAILED(hr)) {
			Logger::Error(std::format("バックバッファの取得に失敗しました。inde"
			                          "x={}、HRESULT=0x{:08X}",
			                          index, static_cast<unsigned long>(hr)));
			return false;
		}

		// この画像に対応するRTVを作成する
		device_->CreateRenderTargetView(backBuffers_[index].Get(), nullptr,
		                                handle);

		// 次のRTVの格納位置へ進む
		handle.ptr += rtvDescriptorSize_;
	}

	return true;
}

bool D3D12Graphics::CreateCommandObjects() {
	for (auto &frame : frames_) {
		HRESULT hr = device_->CreateCommandAllocator(
		    D3D12_COMMAND_LIST_TYPE_DIRECT,
		    IID_PPV_ARGS(frame.allocator.GetAddressOf()));

		if (FAILED(hr)) {
			Logger::Error(std::format(
			    "CreateCommandAllocatorに失敗しました。HRESULT=0x{:08X}",
			    static_cast<unsigned long>(hr)));
			return false;
		}

		hr = device_->CreateCommandList(
		    0, D3D12_COMMAND_LIST_TYPE_DIRECT, frame.allocator.Get(), nullptr,
		    IID_PPV_ARGS(frame.commands.GetAddressOf()));

		if (FAILED(hr)) {
			Logger::Error(
			    std::format("CreateCommandListに失敗しました。HRESULT=0x{:08X}",
			                static_cast<unsigned long>(hr)));
			return false;
		}

		// 作成直後は記録中なので、いったん閉じる
		hr = frame.commands->Close();

		if (FAILED(hr)) {
			Logger::Error(std::format(
			    "作成直後のコマンドリストを閉じられませんでした。HRESULT=0x{:08X}",
			    static_cast<unsigned long>(hr)));
			return false;
		}
	}
	return true;
}

bool D3D12Graphics::CreateSynchronizationObjects() {
	fenceValue_ = 0;

	HRESULT hr = device_->CreateFence(fenceValue_, D3D12_FENCE_FLAG_NONE,
	                                  IID_PPV_ARGS(fence_.GetAddressOf()));

	if (FAILED(hr)) {
		Logger::Error(std::format("CreateFenceに失敗しました。HRESULT=0x{:08X}",
		                          static_cast<unsigned long>(hr)));
		return false;
	}

	// 初期状態は未通知の、自動リセットイベントを作成する
	fenceEvent_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);

	if (!fenceEvent_) {
		const DWORD error = GetLastError();
		Logger::Error(std::format(
		    "GPU待機用CreateEventWに失敗しました。Win32=0x{:08X}", error));
		return false;
	}

	return true;
}

bool D3D12Graphics::WaitForGpu() {
	if (!device_ || !commandQueue_ || !fence_ || !fenceEvent_) {
		Logger::Error(
		    "WaitForGpu: GPUとの同期に必要なオブジェクトがありません。");
		return false;
	}

	UINT64 value = 0;
	return SignalGpu(value) && WaitForFence(value);
}

bool D3D12Graphics::SignalGpu(UINT64 &value) {
	const UINT64 targetValue = ++fenceValue_;

	// 先に送った命令の実行後、フェンスをこの値に更新させる
	HRESULT hr = commandQueue_->Signal(fence_.Get(), targetValue);

	if (FAILED(hr)) {
		Logger::Error(std::format(
		    "コマンドキューのSignalに失敗しました。fence={}、HRESULT=0x{:08X}",
		    targetValue, static_cast<unsigned long>(hr)));
		const HRESULT reason = device_->GetDeviceRemovedReason();

		if (FAILED(reason)) {
			Logger::Error(std::format(
			    "GPUデバイスが使用できなくなりました。reason=0x{:08X}",
			    static_cast<unsigned long>(reason)));
		}

		return false;
	}

	value = targetValue;
	return true;
}

bool D3D12Graphics::WaitForFence(UINT64 targetValue) {
	const UINT64 completed = fence_->GetCompletedValue();
	if (completed >= targetValue && completed != UINT64_MAX)
		return true;

	if (completed < targetValue) {
		const HRESULT hr = fence_->SetEventOnCompletion(targetValue, fenceEvent_);

		if (FAILED(hr)) {
			Logger::Error(std::format("SetEventOnCompletionに失敗しました。fenc"
			                          "e={}、HRESULT=0x{:08X}",
			                          targetValue,
			                          static_cast<unsigned long>(hr)));
			return false;
		}

		DWORD result = WaitForSingleObject(fenceEvent_, INFINITE);

		if (result != WAIT_OBJECT_0) {
			if (result == WAIT_FAILED) {
				const DWORD error = GetLastError();
				Logger::Error(std::format(
				    "GPU完了待機に失敗しました。Win32=0x{:08X}", error));
			} else {
				Logger::Error(std::format(
				    "GPU完了待機が予期しない結果を返しました。result=0x{:08X}",
				    result));
			}

			return false;
		}
	}

	// GPUの異常による待機解除も確認する
	const HRESULT hr = device_->GetDeviceRemovedReason();

	if (FAILED(hr)) {
		Logger::Error(
		    std::format("GPUデバイスが使用できなくなりました。reason=0x{:08X}",
		                static_cast<unsigned long>(hr)));
		return false;
	}

	return true;
}

void D3D12Graphics::EnableDebugLayer() {
#if defined(_DEBUG)
	Microsoft::WRL::ComPtr<ID3D12Debug> debug;

	HRESULT hr = D3D12GetDebugInterface(IID_PPV_ARGS(debug.GetAddressOf()));

	if (SUCCEEDED(hr)) {
		debug->EnableDebugLayer();
		Logger::Info("D3D12のデバッグレイヤーを有効にしました。");
	} else {
		Logger::Warning(std::format(
		    "D3D12のデバッグレイヤーを有効にできませんでした。HRESULT=0x{:08X}",
		    static_cast<unsigned long>(hr)));
	}
#endif
}

void D3D12Graphics::UpdateViewport(int width, int height) {
	viewport_ = {};
	viewport_.Width = static_cast<float>(width);
	viewport_.Height = static_cast<float>(height);
	viewport_.MinDepth = 0.0f;
	viewport_.MaxDepth = 1.0f;

	scissor_ = {};
	scissor_.right = static_cast<LONG>(width);
	scissor_.bottom = static_cast<LONG>(height);
}

bool D3D12Graphics::CreateDepthBuffer(int width, int height) {
	// DSVを1個格納するヒープ
	D3D12_DESCRIPTOR_HEAP_DESC heapDesc{};
	heapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
	heapDesc.NumDescriptors = 1;

	HRESULT hr = device_->CreateDescriptorHeap(
	    &heapDesc, IID_PPV_ARGS(dsvHeap_.GetAddressOf()));

	if (FAILED(hr)) {
		Logger::Error(
		    std::format("DSVヒープの作成に失敗しました。HRESULT=0x{:08X}",
		                static_cast<unsigned long>(hr)));
		return false;
	}

	// GPU側のメモリに作成する
	D3D12_HEAP_PROPERTIES heapProperties{};
	heapProperties.Type = D3D12_HEAP_TYPE_DEFAULT;
	heapProperties.CreationNodeMask = 1;
	heapProperties.VisibleNodeMask = 1;

	D3D12_RESOURCE_DESC desc{};
	desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
	desc.Width = static_cast<UINT64>(width);
	desc.Height = static_cast<UINT>(height);
	desc.DepthOrArraySize = 1;
	desc.MipLevels = 1;
	desc.Format = GetDepthStencilFormat();
	desc.SampleDesc.Count = 1;
	desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
	desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;

	// 通常の深度判定では1が最も奥
	D3D12_CLEAR_VALUE clearValue{};
	clearValue.Format = GetDepthStencilFormat();
	clearValue.DepthStencil.Depth = 1.0f;

	hr = device_->CreateCommittedResource(
	    &heapProperties, D3D12_HEAP_FLAG_NONE, &desc,
	    D3D12_RESOURCE_STATE_DEPTH_WRITE, &clearValue,
	    IID_PPV_ARGS(depthBuffer_.GetAddressOf()));

	if (FAILED(hr)) {
		Logger::Error(
		    std::format("深度バッファの作成に失敗しました。HRESULT=0x{:08X}",
		                static_cast<unsigned long>(hr)));
		return false;
	}

	D3D12_DEPTH_STENCIL_VIEW_DESC viewDesc{};
	viewDesc.Format = GetDepthStencilFormat();
	viewDesc.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;

	device_->CreateDepthStencilView(
	    depthBuffer_.Get(), &viewDesc,
	    dsvHeap_->GetCPUDescriptorHandleForHeapStart());

	Logger::Info(
	    std::format("深度バッファを作成しました。{}x{}", width, height));

	return true;
}

UINT D3D12Graphics::GetBufferCount() const {
	return kBufferCount;
}

DXGI_FORMAT D3D12Graphics::GetRenderTargetFormat() const {
	return kRenderTargetFormat;
}

DXGI_FORMAT D3D12Graphics::GetDepthStencilFormat() const {
	return kDepthStencilFormat;
}
