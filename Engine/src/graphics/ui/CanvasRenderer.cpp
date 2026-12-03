#include "graphics/ui/CanvasRenderer.h"
#include "graphics/material/Texture.h"
#include "graphics/render/D3D12Graphics.h"
#include "graphics/render/ShaderCompiler.h"
#include "platform/windows/PathUtils.h"
#include "platform/windows/TextRasterizer.h"
#include "scene/Scene.h"
#include "ui/CanvasLayout.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <exception>
#include <format>
#include <map>
#include <set>
#include <stdexcept>
#include <system_error>
#include <vector>
#include <wincodec.h>

using Microsoft::WRL::ComPtr;

namespace {
constexpr std::size_t kMaximumBytes = 128 * 1024 * 1024;
constexpr UINT kDescriptorCount =
    static_cast<UINT>(CanvasLayout::kMaximumElements * 2);
constexpr UINT kElementConstants = 16;

std::size_t RgbaBytes(std::array<UINT, 2> size) {
	return static_cast<std::size_t>(size[0]) * size[1] * 4;
}

/// <summary>
/// 描画準備のHRESULTを例外へ変換する
/// </summary>
/// <param name="result">GPUまたはCOMの戻り値</param>
/// <param name="operation">失敗した処理の名前</param>
void Require(HRESULT result, const char *operation) {
	if (FAILED(result))
		throw std::runtime_error(
		    std::format("{} failed: 0x{:08X}", operation,
		                static_cast<unsigned long>(result)));
}

using ButtonStates = std::map<SceneObjectId, UIButtonVisual::State>;

ButtonStates ReadButtonStates(const Scene &scene, std::span<const UIButtonVisual> visuals) {
	ButtonStates states;
	if (visuals.size() > CanvasLayout::kMaximumElements)
		throw std::runtime_error("Too many Button visual states.");
	for (const auto &visual : visuals) {
		const auto *object = scene.FindObject(visual.object);

		if (!object || !object->button ||
		    visual.state < UIButtonVisual::State::NORMAL ||
		    visual.state > UIButtonVisual::State::DISABLED ||
		    !states.emplace(visual.object, visual.state).second)
			throw std::runtime_error("Invalid Button visual state.");
	}
	return states;
}

std::array<float, 4> TintedColor(const ButtonStates &states, const SceneObject &object,
                                 SceneObjectId id, const std::array<float, 4> &base, bool text) {
	auto result = base;
	if (!object.button ||
	    (text && object.image && object.image->enabled &&
	     object.image->color[3] > 0))
		return result;
	const auto &button = *object.button;
	const auto found = states.find(id);
	const auto state = (!button.enabled || !button.interactable)
	                       ? UIButtonVisual::State::DISABLED
	                   : found == states.end()
	                       ? UIButtonVisual::State::NORMAL
	                       : found->second;
	const auto &tint =
	    state == UIButtonVisual::State::DISABLED  ? button.disabledColor
	    : state == UIButtonVisual::State::PRESSED ? button.pressedColor
	    : state == UIButtonVisual::State::HIGHLIGHTED
	        ? button.highlightedColor
	        : button.normalColor;
	for (std::size_t i = 0; i < 4; ++i)
		result[i] *= tint[i];
	return result;
}

std::array<float, 4> ApplyImageFill(const ImageComponent &image, UIRect &bounds) {
	std::array<float, 4> uv{0, 0, 1, 1};
	const auto amount = image.fillAmount;
	const auto remaining = 1 - amount;
	using Origin = ImageComponent::FillOrigin;

	if (image.fillOrigin == Origin::LEFT ||
	    image.fillOrigin == Origin::RIGHT) {
		if (image.fillOrigin == Origin::RIGHT) {
			bounds.x += bounds.width * remaining;
			uv[0] = remaining;
		}

		bounds.width *= amount;
		uv[2] = amount;
	} else {
		if (image.fillOrigin == Origin::BOTTOM) {
			bounds.y += bounds.height * remaining;
			uv[1] = remaining;
		}

		bounds.height *= amount;
		uv[3] = amount;
	}
	return uv;
}
} // namespace

struct CanvasRenderer::Impl {
	explicit Impl(D3D12Graphics &value) : graphics(value) {
	}

	struct Command {
		std::shared_ptr<Texture> texture;
		UIRect rect;
		UITransform transform;
		std::array<float, 4> color{};
		std::array<float, 4> uv{0, 0, 1, 1};
		bool background{};
	};

	struct TextEntry {
		TextComponent settings;
		int width = 0, height = 0;
		float scale = 1;
		std::shared_ptr<Texture> texture;
	};

	struct ImageEntry {
		std::filesystem::file_time_type modified;
		std::uintmax_t size = 0;
		std::shared_ptr<Texture> texture;
	};

	struct FrameCommands {
		std::vector<Command> commands;
		std::map<SceneObjectId, TextEntry> texts;
		std::map<std::filesystem::path, ImageEntry> images;
		std::set<const Texture *> counted;
		std::size_t bytes = 0;

		void Account(const std::shared_ptr<Texture> &texture) {
			if (counted.insert(texture.get()).second) {
				const auto size = RgbaBytes(texture->GetSize());
				if (size > kMaximumBytes - bytes)
					throw std::runtime_error("UI textures exceed 128 MiB.");
				bytes += size;
			}
		}
	};

	std::shared_ptr<Texture> GetFrameImage(const ImageComponent &image, FrameCommands &frame) {
		std::shared_ptr<Texture> texture;

		if (image.texture.empty()) {
			if (!white) {
				auto candidate = std::make_shared<Texture>();
				const std::array<std::uint8_t, 4> pixel{255, 255,
				                                        255, 255};
				if (!candidate->CreateFromRGBA(
				        graphics.GetDevice(),
				        graphics.GetCommandQueue(), 1, 1, pixel))
					throw std::runtime_error(
					    "Could not create solid UI image.");
				white = std::move(candidate);
			}

			texture = white;
		} else {
			const auto path =
			    PathUtils::ResolveFromExecutable(image.texture)
			        .lexically_normal();
			auto found = frame.images.find(path);

			if (found == frame.images.end()) {
				const auto pinned = preparedImages.find(path);

				if (pinned != preparedImages.end()) {
					found =
					    frame.images.emplace(path, pinned->second).first;
				} else {
					found = frame.images.emplace(
					                  path, UpdateImage(path, kMaximumBytes - frame.bytes))
					            .first;
				}
			}

			texture = found->second.texture;
		}
		return texture;
	}

	void AppendImage(FrameCommands &frame, const ButtonStates &states, const SceneObject &object,
	                 const UIElement &element, bool background) {
		if (object.image && object.image->enabled &&
		    object.image->color[3] > 0 &&
		    object.image->fillAmount > 0) {
			const auto &image = *object.image;
			auto texture = GetFrameImage(image, frame);

			frame.Account(texture);
			const auto &r = element.rect;
			auto bounds = r;

			if (image.preserveAspect && !image.texture.empty()) {
				const auto [imageWidth, imageHeight] = texture->GetSize();
				const float scale = (std::min)(r.width / static_cast<float>(imageWidth),
				                               r.height / static_cast<float>(imageHeight));
				bounds.width = static_cast<float>(imageWidth) * scale;
				bounds.height = static_cast<float>(imageHeight) * scale;
				bounds.x += (r.width - bounds.width) * .5f;
				bounds.y += (r.height - bounds.height) * .5f;
			}

			const auto uv = ApplyImageFill(image, bounds);

			frame.commands.push_back(
			    {std::move(texture), bounds, element.transform,
			     TintedColor(states, object, element.object, image.color, false), uv, background});
		}
	}

	void AppendText(FrameCommands &frame, const ButtonStates &states, const SceneObject &object,
	                const UIElement &element, bool background, std::string &error) {
		const auto &r = element.rect;
		if (object.text && object.text->enabled &&
		    !object.text->text.empty() && object.text->color[3] > 0) {
			if (r.width > 4096 || r.height > 4096)
				throw std::runtime_error(
				    "UI text rectangles support up to "
				    "4096 pixels per side.");
			const int w = (std::max)(1, static_cast<int>(
			                                std::ceil(r.width))),
			          h = (std::max)(1, static_cast<int>(
			                                std::ceil(r.height)));
			auto settings = *object.text;
			settings.color = {1, 1, 1, 1};
			TextEntry entry;
			const auto cached = texts.find(element.object);
			if (cached != texts.end() &&
			    cached->second.settings == settings &&
			    cached->second.width == w &&
			    cached->second.height == h &&
			    cached->second.scale == element.scale)
				entry = cached->second;
			else {
				if (RgbaBytes({static_cast<UINT>(w), static_cast<UINT>(h)}) >
				    kMaximumBytes - frame.bytes)
					throw std::runtime_error(
					    "UI text exceeds 128 MiB.");
				std::vector<std::uint8_t> pixels;
				if (!rasterizer.Rasterize(
				        settings, w, h, element.scale, pixels, error))
					throw std::runtime_error(error);
				entry = {settings, w, h, element.scale,
				         std::make_shared<Texture>()};
				if (!entry.texture->CreateFromRGBA(
				        graphics.GetDevice(),
				        graphics.GetCommandQueue(),
				        static_cast<UINT>(w), static_cast<UINT>(h),
				        pixels))
					throw std::runtime_error(
					    "Could not upload UI text.");
			}

			frame.Account(entry.texture);
			frame.commands.push_back(
			    {entry.texture, r, element.transform,
			     TintedColor(states, object, element.object, object.text->color, true),
			     {0, 0, 1, 1}, background});
			frame.texts.emplace(element.object, std::move(entry));
		}
	}

	void WriteDescriptors(const std::vector<Command> &frameCommands) {
		if (!frameCommands.empty()) {
			Initialize();
			auto *device = graphics.GetDevice();
			auto descriptor = GetHeap()->GetCPUDescriptorHandleForHeapStart();
			const UINT stride = device->GetDescriptorHandleIncrementSize(
			    D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
			for (const auto &command : frameCommands) {
				auto *resource = command.texture->GetResource();
				const auto desc = resource->GetDesc();
				D3D12_SHADER_RESOURCE_VIEW_DESC view{};
				view.Format = desc.Format;
				view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
				view.Shader4ComponentMapping =
				    D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
				view.Texture2D.MipLevels = desc.MipLevels;
				device->CreateShaderResourceView(resource, &view, descriptor);
				descriptor.ptr += stride;
			}
		}
	}

	D3D12Graphics &graphics;
	TextRasterizer rasterizer;
	ComPtr<IWICImagingFactory> imaging;
	ComPtr<ID3D12RootSignature> root;
	ComPtr<ID3D12PipelineState> pipeline;
	ComPtr<ID3D12DescriptorHeap> heaps[D3D12Graphics::kFramesInFlight];
	ID3D12DescriptorHeap *GetHeap() const {
		return heaps[graphics.GetFrameIndex()].Get();
	}
	std::shared_ptr<Texture> white;
	std::map<SceneObjectId, TextEntry> texts;
	std::map<std::filesystem::path, ImageEntry> images;
	std::map<std::filesystem::path, ImageEntry> preparedImages;
	std::vector<Command> commands;
	int width = 0, height = 0;
	bool prepared = false;
	Failure failure = Failure::FAIL;

	/// <summary>
	/// UIに固有のシェーダー・合成方法・画像ディスクリプターを初回だけ作る
	/// </summary>
	void Initialize() {
		if (pipeline)
			return;
		auto *device = graphics.GetDevice();
		if (!device)
			throw std::runtime_error("Canvas renderer has no GPU device.");
		ShaderCompiler compiler;
		if (!compiler.Initialize())
			throw std::runtime_error("Could not initialize UI shaders.");
		const auto shaderRoot =
		    PathUtils::ResolveFromExecutable(L"resources/engine/shaders/ui");
		const auto vs = compiler.Compile(
		    (shaderRoot / L"Canvas.VS.hlsl").wstring(), L"main", L"vs_6_0");
		const auto ps = compiler.Compile(
		    (shaderRoot / L"Canvas.PS.hlsl").wstring(), L"main", L"ps_6_0");
		if (!vs || !ps)
			throw std::runtime_error("Could not compile UI shaders.");
		D3D12_DESCRIPTOR_RANGE range{};
		range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
		range.NumDescriptors = 1;
		D3D12_ROOT_PARAMETER parameters[2]{};
		parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
		parameters[0].Constants.Num32BitValues = kElementConstants;
		parameters[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
		parameters[1].ParameterType =
		    D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
		parameters[1].DescriptorTable = {1, &range};
		parameters[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
		D3D12_STATIC_SAMPLER_DESC sampler{};
		sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
		sampler.AddressU = sampler.AddressV = sampler.AddressW =
		    D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
		sampler.MaxLOD = D3D12_FLOAT32_MAX;
		sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
		sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
		D3D12_ROOT_SIGNATURE_DESC signature{};
		signature.NumParameters = 2;
		signature.pParameters = parameters;
		signature.NumStaticSamplers = 1;
		signature.pStaticSamplers = &sampler;
		ComPtr<ID3DBlob> serialized, errors;
		Require(D3D12SerializeRootSignature(
		            &signature, D3D_ROOT_SIGNATURE_VERSION_1,
		            serialized.GetAddressOf(), errors.GetAddressOf()),
		        "Serialize Canvas root signature");
		ComPtr<ID3D12RootSignature> nextRoot;
		Require(
		    device->CreateRootSignature(0, serialized->GetBufferPointer(),
		                                serialized->GetBufferSize(),
		                                IID_PPV_ARGS(nextRoot.GetAddressOf())),
		    "Create Canvas root signature");
		D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
		desc.pRootSignature = nextRoot.Get();
		desc.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
		desc.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
		desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
		desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
		desc.RasterizerState.DepthClipEnable = TRUE;
		auto &blend = desc.BlendState.RenderTarget[0];
		blend.BlendEnable = TRUE;
		blend.SrcBlend = D3D12_BLEND_SRC_ALPHA;
		blend.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
		blend.BlendOp = D3D12_BLEND_OP_ADD;
		blend.SrcBlendAlpha = D3D12_BLEND_ONE;
		blend.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
		blend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
		blend.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
		desc.DepthStencilState.DepthEnable = FALSE;
		desc.DepthStencilState.StencilEnable = FALSE;
		desc.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
		desc.SampleMask = UINT_MAX;
		desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
		desc.NumRenderTargets = 1;
		desc.RTVFormats[0] = graphics.GetRenderTargetFormat();
		desc.SampleDesc.Count = 1;
		ComPtr<ID3D12PipelineState> nextPipeline;
		Require(device->CreateGraphicsPipelineState(
		            &desc, IID_PPV_ARGS(nextPipeline.GetAddressOf())),
		        "Create Canvas pipeline");
		D3D12_DESCRIPTOR_HEAP_DESC heapDesc{};
		heapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
		heapDesc.NumDescriptors = kDescriptorCount;
		heapDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
		ComPtr<ID3D12DescriptorHeap> nextHeaps[D3D12Graphics::kFramesInFlight];
		for (auto &heap : nextHeaps)
			Require(device->CreateDescriptorHeap(
			            &heapDesc, IID_PPV_ARGS(heap.GetAddressOf())),
			        "Create Canvas image heap");
		root = std::move(nextRoot);
		pipeline = std::move(nextPipeline);
		for (UINT i = 0; i < D3D12Graphics::kFramesInFlight; ++i)
			heaps[i] = std::move(nextHeaps[i]);
	}

	/// <summary>
	/// 復号する前に画像サイズを確認し、巨大なUI素材を拒否する
	/// </summary>
	/// <param name="path">画像の絶対参照</param>
	/// <returns>RGBAの必要バイト数。無効な画像は例外</returns>
	std::size_t ImageBytes(const std::filesystem::path &path) {
		if (!imaging)
			Require(CoCreateInstance(CLSID_WICImagingFactory, nullptr,
			                         CLSCTX_INPROC_SERVER,
			                         IID_PPV_ARGS(imaging.GetAddressOf())),
			        "Create UI image factory");
		ComPtr<IWICBitmapDecoder> decoder;
		Require(imaging->CreateDecoderFromFilename(
		            path.c_str(), nullptr, GENERIC_READ,
		            WICDecodeMetadataCacheOnDemand, decoder.GetAddressOf()),
		        "Open UI image");
		ComPtr<IWICBitmapFrameDecode> frame;
		Require(decoder->GetFrame(0, frame.GetAddressOf()),
		        "Read UI image frame");
		UINT w = 0, h = 0;
		Require(frame->GetSize(&w, &h), "Read UI image size");
		if (!w || !h || w > 4096 || h > 4096)
			throw std::runtime_error(
			    "UI images support dimensions from 1 to 4096 pixels.");
		return RgbaBytes({w, h});
	}

	std::shared_ptr<Texture> LoadImage(const std::filesystem::path &path,
	                                   std::size_t availableBytes) {
		if (ImageBytes(path) > availableBytes)
			throw std::runtime_error("UI images exceed 128 MiB.");
		auto texture = std::make_shared<Texture>();
		if (!texture->Load(graphics.GetDevice(), graphics.GetCommandQueue(), path))
			throw std::runtime_error("Could not load UI image.");
		if (RgbaBytes(texture->GetSize()) > availableBytes)
			throw std::runtime_error("UI images exceed 128 MiB.");
		return texture;
	}

	/// <summary>
	/// 編集プレビューでは、外部保存の途中で読めない画像の表示を保持する
	/// </summary>
	ImageEntry UpdateImage(const std::filesystem::path &path,
	                       std::size_t availableBytes) {
		const auto cached = images.find(path);
		const bool keepPreview = failure == Failure::SKIP_ELEMENT &&
		                         cached != images.end();
		std::error_code fileError;
		const auto modified = std::filesystem::last_write_time(path, fileError);
		const auto size = fileError ? 0 : std::filesystem::file_size(path, fileError);
		if (fileError) {
			if (keepPreview)
				return cached->second;
			throw std::filesystem::filesystem_error("Could not inspect UI image",
			                                        path, fileError);
		}
		if (cached != images.end() && cached->second.modified == modified &&
		    cached->second.size == size) {
			return cached->second;
		}

		try {
			return {modified, size, LoadImage(path, availableBytes)};
		} catch (const std::bad_alloc &) {
			throw;
		} catch (const std::exception &) {
			if (!keepPreview)
				throw;
			// 同じ壊れた版を毎フレーム復号せず、次の変更を待つ。
			return {modified, size, cached->second.texture};
		}
	}
};

CanvasRenderer::CanvasRenderer(D3D12Graphics &graphics, Failure failure)
    : impl_(std::make_unique<Impl>(graphics)) {
	impl_->failure = failure;
}

CanvasRenderer::~CanvasRenderer() = default;

bool CanvasRenderer::PrepareImages(std::span<const std::filesystem::path> paths,
                                   std::string &error) {
	try {
		auto &p = *impl_;
		decltype(p.preparedImages) additions;
		std::size_t bytes = 0;

		for (const auto &[path, entry] : p.preparedImages) {
			(void)path;
			bytes += RgbaBytes(entry.texture->GetSize());
		}
		if (bytes > kMaximumBytes)
			throw std::runtime_error("Prepared UI images exceed 128 MiB.");

		for (const auto &source : paths) {
			if (source.empty())
				continue;
			const auto path =
			    PathUtils::ResolveFromExecutable(source).lexically_normal();
			if (p.preparedImages.contains(path) || additions.contains(path))
				continue;
			Impl::ImageEntry entry;
			entry.texture = p.LoadImage(path, kMaximumBytes - bytes);
			bytes += RgbaBytes(entry.texture->GetSize());
			additions.emplace(path, std::move(entry));
		}

		p.preparedImages.merge(additions);
		error.clear();
		return true;
	} catch (const std::exception &exception) {
		error = exception.what();
		return false;
	}
}

void CanvasRenderer::ClearPreparedImages() {
	impl_->preparedImages.clear();
}

bool CanvasRenderer::ReloadImage(const std::filesystem::path &path,
                                 std::string &error) {
	try {
		const auto absolute = PathUtils::ResolveFromExecutable(path);
		std::vector<Impl::ImageEntry *> matching;
		std::size_t availableBytes = kMaximumBytes;
		for (auto *cache : {&impl_->images, &impl_->preparedImages}) {
			const auto firstMatch = matching.size();
			std::set<const Texture *> retained;
			std::size_t retainedBytes = 0;
			for (auto &[cachedPath, entry] : *cache) {
				if (PathUtils::IsSameFile(absolute, cachedPath)) {
					matching.push_back(&entry);
				} else if (retained.insert(entry.texture.get()).second) {
					retainedBytes += RgbaBytes(entry.texture->GetSize());
				}
			}
			if (matching.size() != firstMatch) {
				availableBytes = (std::min)(
				    availableBytes, kMaximumBytes - (std::min)(retainedBytes, kMaximumBytes));
			}
		}

		if (!matching.empty()) {
			const Impl::ImageEntry replacement{
			    std::filesystem::last_write_time(absolute),
			    std::filesystem::file_size(absolute),
			    impl_->LoadImage(absolute, availableBytes)};
			for (auto *entry : matching)
				*entry = replacement;
		}
		error.clear();
		return true;
	} catch (const std::exception &exception) {
		error = exception.what();
		return false;
	}
}

bool CanvasRenderer::Update(const Scene &scene, int width, int height,
                            std::string &error,
                            std::span<const UIButtonVisual> visuals, bool includeOverlay) {
	auto &p = *impl_;
	p.prepared = false;
	SceneObjectId current = 0;

	try {
		const auto states = ReadButtonStates(scene, visuals);
		std::vector<UIElement> elements;
		if (!CanvasLayout::Collect(scene, width, height, elements, error,
		                           nullptr, p.failure == Failure::SKIP_ELEMENT))
			return false;
		Impl::FrameCommands frame;

		for (const auto &element : elements) {
			const bool background = scene.FindObject(element.canvas)->canvas->background;
			if (!background && !includeOverlay)
				continue;

			try {
				current = element.object;
				if (!element.IntersectsViewport(width, height))
					continue;
				const auto &object = *scene.FindObject(element.object);
				p.AppendImage(frame, states, object, element, background);
				p.AppendText(frame, states, object, element, background, error);
			} catch (const std::bad_alloc &) {
				throw;
			} catch (const std::exception &) {
				if (p.failure == Failure::FAIL)
					throw;
			}
		}

		p.WriteDescriptors(frame.commands);
		p.commands.swap(frame.commands);
		p.texts.swap(frame.texts);
		p.images.swap(frame.images);
		p.width = width;
		p.height = height;
		p.prepared = true;
		error.clear();
		return true;
	} catch (const std::exception &exception) {
		error =
		    std::format("Canvas object ID {}: {}", current, exception.what());
		return false;
	}
}

void CanvasRenderer::Draw(bool background) const {
	const auto &p = *impl_;
	if (!p.prepared || p.commands.empty())
		return;
	auto *list = p.graphics.GetCommandList();
	if (!list)
		return;
	p.graphics.RetainForFrame(p.root.Get());
	p.graphics.RetainForFrame(p.pipeline.Get());
	p.graphics.RetainForFrame(p.GetHeap());
	ID3D12DescriptorHeap *heaps[]{p.GetHeap()};
	list->SetDescriptorHeaps(1, heaps);
	list->SetGraphicsRootSignature(p.root.Get());
	list->SetPipelineState(p.pipeline.Get());
	list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	auto descriptor = p.GetHeap()->GetGPUDescriptorHandleForHeapStart();
	const UINT stride =
	    p.graphics.GetDevice()->GetDescriptorHandleIncrementSize(
	        D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
	for (const auto &command : p.commands) {
		if (command.background != background) {
			descriptor.ptr += stride;
			continue;
		}
		p.graphics.RetainForFrame(command.texture);
		const auto &r = command.rect;
		const auto &transform = command.transform;
		const auto &color = command.color;
		const auto [x, y] = transform.ToScreen(r.x, r.y);
		const float sx = 2.f / static_cast<float>(p.width),
		            sy = -2.f / static_cast<float>(p.height);
		const float constants[]{sx * x - 1,
		                        sy * y + 1,
		                        sx * transform.cosine * r.width,
		                        sy * transform.sine * r.width,
		                        -sx * transform.sine * r.height,
		                        sy * transform.cosine * r.height,
		                        0, 0,
		                        color[0],
		                        color[1],
		                        color[2],
		                        color[3],
		                        command.uv[0],
		                        command.uv[1],
		                        command.uv[2],
		                        command.uv[3]};
		static_assert(std::size(constants) == kElementConstants);
		list->SetGraphicsRoot32BitConstants(0, kElementConstants, constants, 0);
		list->SetGraphicsRootDescriptorTable(1, descriptor);
		list->DrawInstanced(6, 1, 0, 0);
		descriptor.ptr += stride;
	}
}
