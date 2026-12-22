#include "app/service/screenshot_utils.h"

#include "app/platform/sdl_compat.h"

// SDL includes Windows headers whose macros conflict with protobuf/Abseil.
#ifdef _WIN32
#ifdef DWORD
#undef DWORD
#endif
#ifdef ERROR
#undef ERROR
#endif
#ifdef OVERFLOW
#undef OVERFLOW
#endif
#ifdef IGNORE
#undef IGNORE
#endif
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <memory>
#include <string>
#include <vector>

#ifdef YAZE_SCREENSHOT_HAS_PNG
#include <png.h>
#endif

#include "absl/status/status.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_format.h"
#include "absl/time/clock.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "util/indexed_png.h"
#include "util/macro.h"
#include "util/platform_paths.h"

#ifdef YAZE_USE_SDL3_GPU
#include "imgui/backends/imgui_impl_sdlgpu3.h"
#endif

namespace yaze::test {
namespace {

using SurfacePtr =
    std::unique_ptr<SDL_Surface, decltype(&platform::DestroySurface)>;

const char* ExtensionForFormat(ScreenshotFormat format) {
  return format == ScreenshotFormat::kPng ? ".png" : ".bmp";
}

absl::StatusOr<SDL_Renderer*> GetScreenshotRenderer() {
  if (!ImGui::GetCurrentContext()) {
    return absl::FailedPreconditionError("No ImGui context");
  }
  const ImGuiIO& io = ImGui::GetIO();
#ifdef YAZE_USE_SDL3
  constexpr const char* kBackendName = "imgui_impl_sdlrenderer3";
#else
  constexpr const char* kBackendName = "imgui_impl_sdlrenderer2";
#endif
  if (!io.BackendRendererName ||
      std::strcmp(io.BackendRendererName, kBackendName) != 0) {
    return absl::UnimplementedError(
        "Screenshot capture requires the SDL renderer backend");
  }
  if (!io.BackendRendererUserData) {
    return absl::FailedPreconditionError("SDL renderer not available");
  }
  // Both supported ImGui SDL renderer backends store the main renderer as
  // their first field. Check the backend above before reading that field;
  // Metal/OpenGL backend data has a different layout. Copy avoids aliasing an
  // unrelated private backend struct from this translation unit.
  SDL_Renderer* renderer = nullptr;
  std::memcpy(&renderer, io.BackendRendererUserData, sizeof(renderer));
  if (!renderer) {
    return absl::FailedPreconditionError("SDL renderer not available");
  }
  if (SDL_GetRenderTarget(renderer) != nullptr) {
    return absl::FailedPreconditionError(
        "Screenshot capture requires the main framebuffer render target");
  }
  return renderer;
}

absl::Status GetOutputSize(SDL_Renderer* renderer, int* width, int* height) {
#ifdef YAZE_USE_SDL3
  const bool success = SDL_GetCurrentRenderOutputSize(renderer, width, height);
#else
  const bool success = SDL_GetRendererOutputSize(renderer, width, height) == 0;
#endif
  if (!success) {
    return absl::InternalError(
        absl::StrFormat("Failed to get renderer size: %s", SDL_GetError()));
  }
  if (*width <= 0 || *height <= 0) {
    return absl::FailedPreconditionError("Renderer has no visible framebuffer");
  }
  return absl::OkStatus();
}

absl::StatusOr<SDL_Rect> ClipRegion(const CaptureRegion& region, int width,
                                    int height) {
  if (region.width <= 0 || region.height <= 0) {
    return absl::InvalidArgumentError("Invalid capture region");
  }
  const int64_t left = std::max<int64_t>(0, region.x);
  const int64_t top = std::max<int64_t>(0, region.y);
  const int64_t right =
      std::min<int64_t>(width, static_cast<int64_t>(region.x) + region.width);
  const int64_t bottom =
      std::min<int64_t>(height, static_cast<int64_t>(region.y) + region.height);
  if (right <= left || bottom <= top) {
    return absl::InvalidArgumentError(
        "Capture region is outside the framebuffer");
  }
  return SDL_Rect{static_cast<int>(left), static_cast<int>(top),
                  static_cast<int>(right - left),
                  static_cast<int>(bottom - top)};
}

absl::StatusOr<SurfacePtr> ReadFramebufferRegion(SDL_Renderer* renderer,
                                                 const SDL_Rect& region) {
  // SDL2 intersects readback with the current renderer viewport, even when
  // passed an explicit framebuffer rectangle. ImGui restores the caller's
  // viewport after rendering, so read the full requested region temporarily.
  SDL_Rect previous_viewport;
#ifdef YAZE_USE_SDL3
  if (!SDL_GetRenderViewport(renderer, &previous_viewport)) {
    return absl::InternalError("Failed to get renderer viewport");
  }
  const bool viewport_was_set = SDL_RenderViewportSet(renderer);
  const bool reset = SDL_SetRenderViewport(renderer, nullptr);
#else
  SDL_RenderGetViewport(renderer, &previous_viewport);
  const bool reset = SDL_RenderSetViewport(renderer, nullptr) == 0;
#endif
  SurfacePtr surface(reset ? platform::ReadPixelsToSurface(renderer, region.w,
                                                           region.h, &region)
                           : nullptr,
                     platform::DestroySurface);
#ifdef YAZE_USE_SDL3
  const bool restored = SDL_SetRenderViewport(
      renderer, viewport_was_set ? &previous_viewport : nullptr);
#else
  const bool restored =
      SDL_RenderSetViewport(renderer, &previous_viewport) == 0;
#endif
  if (!restored) {
    return absl::InternalError(absl::StrFormat(
        "Failed to restore screenshot viewport: %s", SDL_GetError()));
  }
  if (!reset) {
    return absl::InternalError(absl::StrFormat(
        "Failed to reset screenshot viewport: %s", SDL_GetError()));
  }
  if (!surface) {
    return absl::InternalError(absl::StrFormat(
        "Failed to read pixels to surface: %s", SDL_GetError()));
  }
  return surface;
}

#ifdef YAZE_USE_SDL3_GPU
bool UsesGpuBackend() {
  if (!ImGui::GetCurrentContext()) {
    return false;
  }
  const char* name = ImGui::GetIO().BackendRendererName;
  return name != nullptr && std::strcmp(name, "imgui_impl_sdlgpu3") == 0;
}

// The SDL GPU backend draws ImGui straight into the window swapchain, which
// cannot be read back, and a hidden service-mode window may not present at
// all. Render this frame's main-viewport draw data again into an offscreen
// texture and download it. Valid between ImGui::Render() and the next frame.
absl::StatusOr<SurfacePtr> ReadGpuFrame() {
  const ImGuiIO& io = ImGui::GetIO();
  if (!io.BackendRendererUserData) {
    return absl::FailedPreconditionError("SDL GPU renderer not available");
  }
  // The backend data begins with the InitInfo it was initialized with; the
  // name check above guarantees the layout (same approach as the renderer
  // backends in GetScreenshotRenderer).
  ImGui_ImplSDLGPU3_InitInfo info;
  std::memcpy(&info, io.BackendRendererUserData, sizeof(info));
  SDL_GPUDevice* device = info.Device;
  ImDrawData* draw_data = ImGui::GetDrawData();
  if (!device || !draw_data || !draw_data->Valid) {
    return absl::FailedPreconditionError("No rendered ImGui frame");
  }
  const int width = static_cast<int>(
      draw_data->DisplaySize.x * draw_data->FramebufferScale.x + 0.5f);
  const int height = static_cast<int>(
      draw_data->DisplaySize.y * draw_data->FramebufferScale.y + 0.5f);
  if (width <= 0 || height <= 0) {
    return absl::FailedPreconditionError("Renderer has no visible framebuffer");
  }
  SDL_PixelFormat pixel_format = SDL_PIXELFORMAT_UNKNOWN;
  switch (info.ColorTargetFormat) {
    case SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM:
    case SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM_SRGB:
      pixel_format = SDL_PIXELFORMAT_BGRA32;
      break;
    case SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM:
    case SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM_SRGB:
      pixel_format = SDL_PIXELFORMAT_RGBA32;
      break;
    default:
      return absl::UnimplementedError(
          "Screenshot capture does not support this GPU color format");
  }

  SDL_GPUTextureCreateInfo texture_info{};
  texture_info.type = SDL_GPU_TEXTURETYPE_2D;
  texture_info.format = info.ColorTargetFormat;
  texture_info.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
  texture_info.width = static_cast<Uint32>(width);
  texture_info.height = static_cast<Uint32>(height);
  texture_info.layer_count_or_depth = 1;
  texture_info.num_levels = 1;
  texture_info.sample_count = SDL_GPU_SAMPLECOUNT_1;
  std::unique_ptr<SDL_GPUTexture, std::function<void(SDL_GPUTexture*)>> texture(
      SDL_CreateGPUTexture(device, &texture_info),
      [device](SDL_GPUTexture* t) { SDL_ReleaseGPUTexture(device, t); });
  const Uint32 pitch = static_cast<Uint32>(width) * 4;
  SDL_GPUTransferBufferCreateInfo transfer_info{};
  transfer_info.usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD;
  transfer_info.size = pitch * static_cast<Uint32>(height);
  std::unique_ptr<SDL_GPUTransferBuffer,
                  std::function<void(SDL_GPUTransferBuffer*)>>
      transfer(SDL_CreateGPUTransferBuffer(device, &transfer_info),
               [device](SDL_GPUTransferBuffer* b) {
                 SDL_ReleaseGPUTransferBuffer(device, b);
               });
  if (!texture || !transfer) {
    return absl::InternalError(absl::StrFormat(
        "Failed to allocate GPU screenshot target: %s", SDL_GetError()));
  }

  SDL_GPUCommandBuffer* commands = SDL_AcquireGPUCommandBuffer(device);
  if (!commands) {
    return absl::InternalError(absl::StrFormat(
        "Failed to acquire GPU command buffer: %s", SDL_GetError()));
  }
  // Uploads cycle their buffers, so preparing the draw data a second time in
  // a frame does not disturb the swapchain pass already submitted.
  ImGui_ImplSDLGPU3_PrepareDrawData(draw_data, commands);
  SDL_GPUColorTargetInfo target{};
  target.texture = texture.get();
  target.clear_color = {0.0f, 0.0f, 0.0f, 1.0f};
  target.load_op = SDL_GPU_LOADOP_CLEAR;
  target.store_op = SDL_GPU_STOREOP_STORE;
  SDL_GPURenderPass* pass =
      SDL_BeginGPURenderPass(commands, &target, 1, nullptr);
  if (!pass) {
    SDL_CancelGPUCommandBuffer(commands);
    return absl::InternalError(absl::StrFormat(
        "Failed to begin GPU screenshot pass: %s", SDL_GetError()));
  }
  ImGui_ImplSDLGPU3_RenderDrawData(draw_data, commands, pass);
  SDL_EndGPURenderPass(pass);
  SDL_GPUCopyPass* copy = SDL_BeginGPUCopyPass(commands);
  SDL_GPUTextureRegion source{};
  source.texture = texture.get();
  source.w = static_cast<Uint32>(width);
  source.h = static_cast<Uint32>(height);
  source.d = 1;
  SDL_GPUTextureTransferInfo destination{};
  destination.transfer_buffer = transfer.get();
  destination.pixels_per_row = static_cast<Uint32>(width);
  destination.rows_per_layer = static_cast<Uint32>(height);
  SDL_DownloadFromGPUTexture(copy, &source, &destination);
  SDL_EndGPUCopyPass(copy);
  SDL_GPUFence* fence = SDL_SubmitGPUCommandBufferAndAcquireFence(commands);
  if (!fence) {
    return absl::InternalError(
        absl::StrFormat("Failed to submit GPU screenshot: %s", SDL_GetError()));
  }
  const bool finished = SDL_WaitForGPUFences(device, true, &fence, 1);
  SDL_ReleaseGPUFence(device, fence);
  if (!finished) {
    return absl::InternalError(
        absl::StrFormat("GPU screenshot did not finish: %s", SDL_GetError()));
  }

  SurfacePtr surface(SDL_CreateSurface(width, height, pixel_format),
                     platform::DestroySurface);
  const auto* pixels = static_cast<const uint8_t*>(
      SDL_MapGPUTransferBuffer(device, transfer.get(), false));
  if (!surface || !pixels) {
    if (pixels) {
      SDL_UnmapGPUTransferBuffer(device, transfer.get());
    }
    return absl::InternalError(absl::StrFormat(
        "Failed to read GPU screenshot pixels: %s", SDL_GetError()));
  }
  for (int y = 0; y < height; ++y) {
    auto* row = static_cast<uint8_t*>(surface->pixels) +
                static_cast<size_t>(y) * surface->pitch;
    std::memcpy(row, pixels + static_cast<size_t>(y) * pitch, pitch);
    // The window shows an opaque frame; keep blended edges opaque too.
    for (int x = 0; x < width; ++x) {
      row[x * 4 + 3] = 0xFF;
    }
  }
  SDL_UnmapGPUTransferBuffer(device, transfer.get());
  return surface;
}

absl::StatusOr<SurfacePtr> CropSurface(SDL_Surface* frame,
                                       const SDL_Rect& region) {
  if (region.x == 0 && region.y == 0 && region.w == frame->w &&
      region.h == frame->h) {
    SurfacePtr copy(SDL_DuplicateSurface(frame), platform::DestroySurface);
    if (!copy) {
      return absl::InternalError("Failed to copy screenshot surface");
    }
    return copy;
  }
  SurfacePtr cropped(SDL_CreateSurface(region.w, region.h, frame->format),
                     platform::DestroySurface);
  if (!cropped) {
    return absl::InternalError("Failed to allocate screenshot crop");
  }
  for (int y = 0; y < region.h; ++y) {
    std::memcpy(static_cast<uint8_t*>(cropped->pixels) +
                    static_cast<size_t>(y) * cropped->pitch,
                static_cast<const uint8_t*>(frame->pixels) +
                    static_cast<size_t>(region.y + y) * frame->pitch +
                    static_cast<size_t>(region.x) * 4,
                static_cast<size_t>(region.w) * 4);
  }
  return cropped;
}
#endif  // YAZE_USE_SDL3_GPU

absl::StatusOr<CaptureRegion> WindowRegion(const ImGuiWindow& window) {
  if (!window.Active || window.Hidden || window.Collapsed) {
    return absl::FailedPreconditionError("Requested window is not visible");
  }
  const ImGuiViewport* viewport = ImGui::GetMainViewport();
  if (window.Viewport != viewport) {
    return absl::UnimplementedError(
        "Detached window screenshots are not supported by the main renderer");
  }
  const ImVec2 scale = ImGui::GetIO().DisplayFramebufferScale;
  if (!std::isfinite(scale.x) || !std::isfinite(scale.y) || scale.x <= 0 ||
      scale.y <= 0) {
    return absl::FailedPreconditionError("Invalid framebuffer scale");
  }
  const double left = std::floor(
      (static_cast<double>(window.Pos.x) - viewport->Pos.x) * scale.x);
  const double top = std::floor(
      (static_cast<double>(window.Pos.y) - viewport->Pos.y) * scale.y);
  const double right = std::ceil(
      (static_cast<double>(window.Pos.x) + window.Size.x - viewport->Pos.x) *
      scale.x);
  const double bottom = std::ceil(
      (static_cast<double>(window.Pos.y) + window.Size.y - viewport->Pos.y) *
      scale.y);
  constexpr double kMinInt = std::numeric_limits<int>::min();
  constexpr double kMaxInt = std::numeric_limits<int>::max();
  if (!std::isfinite(left) || !std::isfinite(top) || !std::isfinite(right) ||
      !std::isfinite(bottom) || left < kMinInt || top < kMinInt ||
      right > kMaxInt || bottom > kMaxInt || right <= left || bottom <= top ||
      right - left > kMaxInt || bottom - top > kMaxInt) {
    return absl::InvalidArgumentError("Invalid window framebuffer bounds");
  }
  return CaptureRegion{static_cast<int>(left), static_cast<int>(top),
                       static_cast<int>(right - left),
                       static_cast<int>(bottom - top)};
}

absl::StatusOr<std::filesystem::path> ScreenshotPath(
    const std::string& preferred_path, ScreenshotFormat format) {
  std::filesystem::path path;
  if (!preferred_path.empty()) {
    path = preferred_path;
    if (!path.has_extension()) {
      path += ExtensionForFormat(format);
    }
  } else {
    ASSIGN_OR_RETURN(
        auto directory,
        util::PlatformPaths::GetAppDataSubdirectory("screenshots"));
    path =
        directory /
        absl::StrFormat("yaze_%lld%s",
                        static_cast<long long>(absl::ToUnixMillis(absl::Now())),
                        ExtensionForFormat(format));
  }
  std::error_code error;
  auto absolute = std::filesystem::absolute(path, error);
  if (error) {
    return absl::InternalError(absl::StrFormat(
        "Failed to resolve screenshot path: %s", error.message()));
  }
  return absolute;
}

absl::Status SaveSurface(SDL_Surface* surface,
                         const std::filesystem::path& path,
                         ScreenshotFormat format) {
  if (format == ScreenshotFormat::kBmp) {
#ifdef YAZE_USE_SDL3
    const bool success = SDL_SaveBMP(surface, path.string().c_str());
#else
    const bool success = SDL_SaveBMP(surface, path.string().c_str()) == 0;
#endif
    return success ? absl::OkStatus()
                   : absl::InternalError(absl::StrFormat(
                         "Failed to save BMP: %s", SDL_GetError()));
  }
#ifdef YAZE_SCREENSHOT_HAS_PNG
  SurfacePtr rgba(
      platform::ConvertSurfaceFormat(surface, SDL_PIXELFORMAT_RGBA32, 0),
      platform::DestroySurface);
  if (!rgba) {
    return absl::InternalError(absl::StrFormat(
        "Failed to convert screenshot pixels: %s", SDL_GetError()));
  }
  // Construct C++ owners before setjmp; libpng's error jump must not bypass
  // their initialization/destruction. RGBA32 defines byte order on any endian.
  std::vector<png_bytep> rows(rgba->h);
  for (int y = 0; y < rgba->h; ++y) {
    rows[y] = static_cast<png_bytep>(rgba->pixels) +
              static_cast<size_t>(y) * rgba->pitch;
  }
  FILE* file = std::fopen(path.string().c_str(), "wb");
  if (!file) {
    return absl::InternalError("Failed to open PNG output file");
  }
  png_structp png =
      png_create_write_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
  png_infop info = png ? png_create_info_struct(png) : nullptr;
  if (!png || !info) {
    if (png) {
      png_destroy_write_struct(&png, nullptr);
    }
    std::fclose(file);
    return absl::InternalError("Failed to initialize PNG encoder");
  }
  if (setjmp(png_jmpbuf(png))) {
    png_destroy_write_struct(&png, &info);
    std::fclose(file);
    return absl::InternalError("Failed to encode PNG screenshot");
  }
  png_init_io(png, file);
  png_set_IHDR(png, info, rgba->w, rgba->h, 8, PNG_COLOR_TYPE_RGBA,
               PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT,
               PNG_FILTER_TYPE_DEFAULT);
  png_write_info(png, info);
  png_write_image(png, rows.data());
  png_write_end(png, nullptr);
  png_destroy_write_struct(&png, &info);
  if (std::fclose(file) != 0) {
    return absl::InternalError("Failed to finish PNG screenshot file");
  }
  return absl::OkStatus();
#else
  // Builds without libpng, such as Windows, use the bundled encoder.
  SurfacePtr rgba(
      platform::ConvertSurfaceFormat(surface, SDL_PIXELFORMAT_RGBA32, 0),
      platform::DestroySurface);
  if (!rgba) {
    return absl::InternalError(absl::StrFormat(
        "Failed to convert screenshot pixels: %s", SDL_GetError()));
  }
  const size_t row_bytes = static_cast<size_t>(rgba->w) * 4;
  std::vector<uint8_t> pixels(row_bytes * rgba->h);
  for (int y = 0; y < rgba->h; ++y) {
    std::memcpy(pixels.data() + y * row_bytes,
                static_cast<const uint8_t*>(rgba->pixels) +
                    static_cast<size_t>(y) * rgba->pitch,
                row_bytes);
  }
  ASSIGN_OR_RETURN(const auto png,
                   util::EncodeRgbaPng(rgba->w, rgba->h, pixels));
  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  file.write(reinterpret_cast<const char*>(png.data()),
             static_cast<std::streamsize>(png.size()));
  file.close();
  return file ? absl::OkStatus()
              : absl::InternalError("Failed to write PNG screenshot file");
#endif
}

void RevealScreenshot([[maybe_unused]] const std::filesystem::path& path) {
#ifdef __APPLE__
  // Use a file URL, not a shell command containing a caller-controlled path.
  std::error_code error;
  const auto absolute = std::filesystem::absolute(path, error);
  if (error) {
    return;
  }
  std::string url = "file://";
  for (const unsigned char byte : absolute.generic_string()) {
    if (absl::ascii_isalnum(byte) || byte == '/' || byte == '-' ||
        byte == '_' || byte == '.' || byte == '~') {
      url += byte;
    } else {
      url += absl::StrFormat("%%%02X", byte);
    }
  }
  (void)SDL_OpenURL(url.c_str());
#endif
}

}  // namespace

absl::StatusOr<ScreenshotFormat> ResolveScreenshotFormat(
    const std::string& path, ScreenshotFormat format) {
  if (format != ScreenshotFormat::kAuto && format != ScreenshotFormat::kPng &&
      format != ScreenshotFormat::kBmp) {
    return absl::InvalidArgumentError("Unknown screenshot format");
  }
  const std::filesystem::path output(path);
  if (!path.empty() &&
      (output.filename().empty() || output.filename() == "." ||
       output.filename() == ".." || path.find('\0') != std::string::npos)) {
    return absl::InvalidArgumentError("Screenshot path must name a file");
  }
  const std::string extension =
      absl::AsciiStrToLower(output.extension().string());
  ScreenshotFormat inferred = ScreenshotFormat::kAuto;
  if (extension == ".png") {
    inferred = ScreenshotFormat::kPng;
  } else if (extension == ".bmp") {
    inferred = ScreenshotFormat::kBmp;
  } else if (!extension.empty()) {
    return absl::InvalidArgumentError(
        "Screenshot extension must be .png or .bmp");
  }
  if (format == ScreenshotFormat::kAuto) {
    format =
        inferred == ScreenshotFormat::kAuto ? ScreenshotFormat::kBmp : inferred;
  } else if (inferred != ScreenshotFormat::kAuto && inferred != format) {
    return absl::InvalidArgumentError(
        "Screenshot extension does not match requested format");
  }
  return format;
}

absl::StatusOr<ScreenshotArtifact> CaptureHarnessScreenshot(
    const std::string& preferred_path, bool reveal_to_user,
    ScreenshotFormat format) {
  return CaptureHarnessScreenshotRegion(std::nullopt, preferred_path,
                                        reveal_to_user, format);
}

absl::StatusOr<ScreenshotArtifact> CaptureHarnessScreenshotRegion(
    const std::optional<CaptureRegion>& region,
    const std::string& preferred_path, bool reveal_to_user,
    ScreenshotFormat format) {
  ASSIGN_OR_RETURN(const auto resolved,
                   ResolveScreenshotFormat(preferred_path, format));
  SurfacePtr surface(nullptr, platform::DestroySurface);
  SDL_Rect clipped{};
#ifdef YAZE_USE_SDL3_GPU
  if (UsesGpuBackend()) {
    ASSIGN_OR_RETURN(auto frame, ReadGpuFrame());
    ASSIGN_OR_RETURN(
        clipped,
        ClipRegion(region.value_or(CaptureRegion{0, 0, frame->w, frame->h}),
                   frame->w, frame->h));
    ASSIGN_OR_RETURN(surface, CropSurface(frame.get(), clipped));
  } else
#endif
  {
    ASSIGN_OR_RETURN(SDL_Renderer * renderer, GetScreenshotRenderer());
    int width = 0;
    int height = 0;
    RETURN_IF_ERROR(GetOutputSize(renderer, &width, &height));
    ASSIGN_OR_RETURN(
        clipped, ClipRegion(region.value_or(CaptureRegion{0, 0, width, height}),
                            width, height));
    ASSIGN_OR_RETURN(surface, ReadFramebufferRegion(renderer, clipped));
  }
  ASSIGN_OR_RETURN(const auto output, ScreenshotPath(preferred_path, resolved));
  if (output.has_parent_path()) {
    std::error_code error;
    std::filesystem::create_directories(output.parent_path(), error);
    if (error) {
      return absl::InternalError(absl::StrFormat(
          "Failed to create screenshot directory: %s", error.message()));
    }
  }
  RETURN_IF_ERROR(SaveSurface(surface.get(), output, resolved));
  std::error_code error;
  const auto bytes = std::filesystem::file_size(output, error);
  if (error) {
    return absl::InternalError(absl::StrFormat(
        "Failed to stat screenshot %s: %s", output.string(), error.message()));
  }
  ScreenshotArtifact artifact{output.string(), clipped.w, clipped.h,
                              static_cast<int64_t>(bytes)};
  if (reveal_to_user) {
    RevealScreenshot(output);
  }
  return artifact;
}

absl::StatusOr<ScreenshotArtifact> CaptureActiveWindow(
    const std::string& preferred_path, bool reveal_to_user,
    ScreenshotFormat format) {
  const ImGuiContext* ctx = ImGui::GetCurrentContext();
  if (!ctx || !ctx->NavWindow) {
    return absl::FailedPreconditionError("No active ImGui window");
  }
  ASSIGN_OR_RETURN(const auto region, WindowRegion(*ctx->NavWindow));
  return CaptureHarnessScreenshotRegion(region, preferred_path, reveal_to_user,
                                        format);
}

absl::StatusOr<ScreenshotArtifact> CaptureWindowByName(
    const std::string& window_name, const std::string& preferred_path,
    bool reveal_to_user, ScreenshotFormat format) {
  if (!ImGui::GetCurrentContext()) {
    return absl::FailedPreconditionError("No ImGui context");
  }
  const ImGuiWindow* window = ImGui::FindWindowByName(window_name.c_str());
  if (!window) {
    return absl::NotFoundError(
        absl::StrFormat("Window '%s' not found", window_name));
  }
  ASSIGN_OR_RETURN(const auto region, WindowRegion(*window));
  return CaptureHarnessScreenshotRegion(region, preferred_path, reveal_to_user,
                                        format);
}

}  // namespace yaze::test
