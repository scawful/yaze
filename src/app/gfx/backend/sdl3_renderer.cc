#ifdef YAZE_USE_SDL3

#include "app/gfx/backend/sdl3_renderer.h"

#include <SDL3/SDL.h>

#include "app/gfx/core/bitmap.h"

namespace yaze {
namespace gfx {

namespace {
#ifdef YAZE_USE_SDL3_GPU
// A native SDL GPU format exposes the backing texture for ImGui viewports.
// SDL can emulate other formats for its renderer without exposing that handle.
constexpr SDL_PixelFormat kEditorTextureFormat = SDL_PIXELFORMAT_RGBA32;
#else
constexpr SDL_PixelFormat kEditorTextureFormat = SDL_PIXELFORMAT_RGBA8888;
#endif
}  // namespace

SDL3Renderer::SDL3Renderer() = default;

SDL3Renderer::~SDL3Renderer() {
  Shutdown();
}

/**
 * @brief Initializes the SDL3 renderer.
 *
 * This function creates an SDL3 renderer and attaches it to the given window.
 * SDL3 simplified renderer creation - no driver index or flags parameter.
 * Use SDL_SetRenderVSync() separately for vsync control.
 */
bool SDL3Renderer::Initialize(SDL_Window* window) {
#ifdef YAZE_USE_SDL3_GPU
  constexpr SDL_GPUShaderFormat kShaderFormats =
      SDL_GPU_SHADERFORMAT_SPIRV | SDL_GPU_SHADERFORMAT_DXIL |
      SDL_GPU_SHADERFORMAT_MSL | SDL_GPU_SHADERFORMAT_METALLIB;
  gpu_device_ = SDL_CreateGPUDevice(kShaderFormats, false, nullptr);
  if (gpu_device_ && SDL_ClaimWindowForGPUDevice(gpu_device_, window)) {
    window_ = window;
    // SDL handles uploads and atlas rendering on the same device that
    // presents ImGui windows. ImGui owns all window render passes.
    renderer_ = SDL_CreateGPURenderer(gpu_device_, nullptr);
  }
  if (renderer_) {
    // SDL requires a render target when submitting an offscreen frame.
    offscreen_target_ = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_RGBA32,
                                          SDL_TEXTUREACCESS_TARGET, 1, 1);
  }
  if (!offscreen_target_ ||
      !SDL_SetRenderTarget(renderer_, offscreen_target_)) {
    SDL_Log("SDL GPU renderer initialization failed: %s", SDL_GetError());
    Shutdown();
    return false;
  }
#else
  // Create an SDL3 renderer.
  // SDL3 API: SDL_CreateRenderer(window, driver_name)
  // Pass nullptr to let SDL choose the best available driver.
  renderer_ = SDL_CreateRenderer(window, nullptr);

  if (renderer_ == nullptr) {
    SDL_Log("SDL_CreateRenderer Error: %s", SDL_GetError());
    return false;
  }

  // Enable vsync for smoother rendering.
  SDL_SetRenderVSync(renderer_, 1);
#endif

  SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND);
  return true;
}

/**
 * @brief Shuts down the renderer.
 */
void SDL3Renderer::Shutdown() {
  if (renderer_) {
    SDL_DestroyRenderer(renderer_);
    renderer_ = nullptr;
  }
#ifdef YAZE_USE_SDL3_GPU
  offscreen_target_ = nullptr;
  if (gpu_device_) {
    if (window_) {
      SDL_ReleaseWindowFromGPUDevice(gpu_device_, window_);
      window_ = nullptr;
    }
    SDL_DestroyGPUDevice(gpu_device_);
    gpu_device_ = nullptr;
  }
#endif
}

/**
 * @brief Creates an SDL_Texture with default streaming access.
 *
 * The texture is created with streaming access, which is suitable for textures
 * that are updated frequently.
 */
TextureHandle SDL3Renderer::CreateTexture(int width, int height) {
  return SDL_CreateTexture(renderer_, kEditorTextureFormat,
                           SDL_TEXTUREACCESS_STREAMING, width, height);
}

TextureHandle SDL3Renderer::CreateRenderTargetTexture(int width, int height) {
  return SDL_CreateTexture(renderer_, kEditorTextureFormat,
                           SDL_TEXTUREACCESS_TARGET, width, height);
}

/**
 * @brief Creates an SDL_Texture with a specific pixel format and access
 * pattern.
 *
 * This is useful for specialized textures like emulator PPU output.
 */
TextureHandle SDL3Renderer::CreateTextureWithFormat(int width, int height,
                                                    uint32_t format,
                                                    int access) {
  return static_cast<TextureHandle>(
      SDL_CreateTexture(renderer_, static_cast<SDL_PixelFormat>(format),
                        static_cast<SDL_TextureAccess>(access), width, height));
}

/**
 * @brief Updates an SDL_Texture with data from a Bitmap.
 *
 * This involves converting the bitmap's surface to the correct format and
 * updating the texture. SDL3 renamed SDL_ConvertSurfaceFormat to
 * SDL_ConvertSurface and removed the flags parameter.
 */
void SDL3Renderer::UpdateTexture(TextureHandle texture, const Bitmap& bitmap) {
  SDL_Surface* surface = bitmap.surface();

  // Validate texture, surface, and surface format
  if (!texture || !surface || surface->format == SDL_PIXELFORMAT_UNKNOWN) {
    return;
  }

  // Validate surface has pixels
  if (!surface->pixels || surface->w <= 0 || surface->h <= 0) {
    return;
  }

  // Upload pixels in the format used to create the editor texture.
  SDL_Surface* converted_surface =
      SDL_ConvertSurface(surface, kEditorTextureFormat);

  if (!converted_surface || !converted_surface->pixels) {
    if (converted_surface) {
      SDL_DestroySurface(converted_surface);
    }
    return;
  }

  // Update the texture with the pixels from the converted surface.
  SDL_UpdateTexture(static_cast<SDL_Texture*>(texture), nullptr,
                    converted_surface->pixels, converted_surface->pitch);

  // SDL3 uses SDL_DestroySurface instead of SDL_FreeSurface
  SDL_DestroySurface(converted_surface);
}

/**
 * @brief Destroys an SDL_Texture.
 */
void SDL3Renderer::DestroyTexture(TextureHandle texture) {
  if (texture) {
    SDL_DestroyTexture(static_cast<SDL_Texture*>(texture));
  }
}

/**
 * @brief Locks a texture for direct pixel access.
 */
bool SDL3Renderer::LockTexture(TextureHandle texture, SDL_Rect* rect,
                               void** pixels, int* pitch) {
  // SDL3 LockTexture now takes SDL_FRect*, but for simplicity we use the
  // integer version when available. In SDL3, LockTexture still accepts
  // SDL_Rect* for the region.
  return SDL_LockTexture(static_cast<SDL_Texture*>(texture), rect, pixels,
                         pitch);
}

/**
 * @brief Unlocks a previously locked texture.
 */
void SDL3Renderer::UnlockTexture(TextureHandle texture) {
  SDL_UnlockTexture(static_cast<SDL_Texture*>(texture));
}

/**
 * @brief Clears the screen with the current draw color.
 */
void SDL3Renderer::Clear() {
#ifdef YAZE_USE_SDL3_GPU
  if (SDL_GetRenderTarget(renderer_) == offscreen_target_) {
    return;
  }
#endif
  SDL_RenderClear(renderer_);
}

/**
 * @brief Presents the rendered frame to the screen.
 */
void SDL3Renderer::Present() {
#ifndef YAZE_USE_SDL3_GPU
  SDL_RenderPresent(renderer_);
#endif
}

/**
 * @brief Copies a texture to the render target.
 *
 * SDL3 renamed SDL_RenderCopy to SDL_RenderTexture and uses SDL_FRect
 * for the destination rectangle.
 */
void SDL3Renderer::RenderCopy(TextureHandle texture, const SDL_Rect* srcrect,
                              const SDL_Rect* dstrect) {
  SDL_FRect src_frect, dst_frect;
  SDL_FRect* src_ptr = ToFRect(srcrect, &src_frect);
  SDL_FRect* dst_ptr = ToFRect(dstrect, &dst_frect);

  // SDL3 API: SDL_RenderTexture(renderer, texture, srcrect, dstrect)
  // Both rectangles use SDL_FRect (float) in SDL3.
  SDL_RenderTexture(renderer_, static_cast<SDL_Texture*>(texture), src_ptr,
                    dst_ptr);
}

/**
 * @brief Sets the render target.
 */
void SDL3Renderer::SetRenderTarget(TextureHandle texture) {
#ifdef YAZE_USE_SDL3_GPU
  if (!texture) {
    texture = offscreen_target_;
  }
#endif
  SDL_SetRenderTarget(renderer_, static_cast<SDL_Texture*>(texture));
}

/**
 * @brief Sets the draw color.
 */
void SDL3Renderer::SetDrawColor(SDL_Color color) {
  SDL_SetRenderDrawColor(renderer_, color.r, color.g, color.b, color.a);
}

/**
 * @brief Convert SDL_Rect (int) to SDL_FRect (float).
 *
 * SDL3 uses floating-point rectangles for many rendering operations.
 * This helper converts integer rectangles to float rectangles.
 *
 * @param rect Input integer rectangle (may be nullptr)
 * @param frect Output float rectangle
 * @return Pointer to frect if rect was valid, nullptr otherwise
 */
SDL_FRect* SDL3Renderer::ToFRect(const SDL_Rect* rect, SDL_FRect* frect) {
  if (!rect || !frect) {
    return nullptr;
  }

  frect->x = static_cast<float>(rect->x);
  frect->y = static_cast<float>(rect->y);
  frect->w = static_cast<float>(rect->w);
  frect->h = static_cast<float>(rect->h);

  return frect;
}

}  // namespace gfx
}  // namespace yaze

#endif  // YAZE_USE_SDL3
