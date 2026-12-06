// gl_metalfx.mm: MetalFX's spatial upscaler for the OpenGL renderer (macOS).
//
// The OpenGL renderer draws its 3D view at a fraction of the screen's pixels
// (gl_settings.txt render_scale), then scales it up. Scaled up as a plain
// bilinear stretch it went soft; MetalFX's spatial scaler (the path tracer's,
// as Apple makes it) keeps its edges and detail. OpenGL and Metal share the
// pictures through IOSurfaces: the view copied into one (an OpenGL texture
// over it), MetalFX scaling it into another, and that copied to the screen.
//
// Built apart from the engine's sources (they are built with their
// structures packed; Objective-C and Metal's are not).

#import <Foundation/Foundation.h>
#import <IOSurface/IOSurface.h>
#import <Metal/Metal.h>
#import <MetalFX/MetalFX.h>
#define GL_SILENCE_DEPRECATION 1
#include <OpenGL/OpenGL.h>
#include <OpenGL/CGLIOSurface.h>
#include <OpenGL/gl3.h>
#include <OpenGL/gl3ext.h>

#include <cstdio>

namespace {

struct Surface {
   IOSurfaceRef io = nullptr;
   GLuint tex = 0, fbo = 0;
   id<MTLTexture> mtl = nil;
   int w = 0, h = 0;
};

id<MTLDevice> g_device = nil;
id<MTLCommandQueue> g_queue = nil;
id<MTLFXSpatialScaler> g_scaler = nil;
Surface g_in, g_out;
int g_scalerInW = 0, g_scalerInH = 0, g_scalerOutW = 0, g_scalerOutH = 0;
bool g_failed = false;

IOSurfaceRef make_surface(int w, int h)
{
   NSDictionary *props = @{
      (id)kIOSurfaceWidth : @(w),
      (id)kIOSurfaceHeight : @(h),
      (id)kIOSurfaceBytesPerElement : @4,
      (id)kIOSurfacePixelFormat : @((uint32_t)'BGRA'),
   };
   return IOSurfaceCreate((__bridge CFDictionaryRef)props);
}

void free_surface(Surface &s)
{
   if (s.fbo)
      glDeleteFramebuffers(1, &s.fbo);
   if (s.tex)
      glDeleteTextures(1, &s.tex);
   s.mtl = nil;
   if (s.io)
      CFRelease(s.io);
   s = Surface();
}

// an IOSurface w x h, an OpenGL rectangle texture over it (in a framebuffer of
// its own, to copy to or from) and a Metal texture over it
bool ensure_surface(Surface &s, int w, int h, MTLTextureUsage usage)
{
   if (s.io && s.w == w && s.h == h)
      return true;
   free_surface(s);
   s.io = make_surface(w, h);
   if (!s.io)
      return false;
   s.w = w;
   s.h = h;
   glGenTextures(1, &s.tex);
   glBindTexture(GL_TEXTURE_RECTANGLE, s.tex);
   const CGLError err = CGLTexImageIOSurface2D(CGLGetCurrentContext(), GL_TEXTURE_RECTANGLE, GL_RGBA, w, h, GL_BGRA,
                                               GL_UNSIGNED_INT_8_8_8_8_REV, s.io, 0);
   glBindTexture(GL_TEXTURE_RECTANGLE, 0);
   if (err != kCGLNoError)
      return false;
   glGenFramebuffers(1, &s.fbo);
   glBindFramebuffer(GL_FRAMEBUFFER, s.fbo);
   glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_RECTANGLE, s.tex, 0);
   const bool complete = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
   glBindFramebuffer(GL_FRAMEBUFFER, 0);
   if (!complete)
      return false;
   MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                                width:NSUInteger(w)
                                                                               height:NSUInteger(h)
                                                                            mipmapped:NO];
   d.usage = usage;
   d.storageMode = MTLStorageModeShared;
   s.mtl = [g_device newTextureWithDescriptor:d iosurface:s.io plane:0];
   return s.mtl != nil;
}

bool ensure_scaler(int inW, int inH, int outW, int outH)
{
   if (g_scaler && g_scalerInW == inW && g_scalerInH == inH && g_scalerOutW == outW && g_scalerOutH == outH)
      return true;
   g_scaler = nil;
   MTLFXSpatialScalerDescriptor *d = [[MTLFXSpatialScalerDescriptor alloc] init];
   d.inputWidth = NSUInteger(inW);
   d.inputHeight = NSUInteger(inH);
   d.outputWidth = NSUInteger(outW);
   d.outputHeight = NSUInteger(outH);
   d.colorTextureFormat = MTLPixelFormatBGRA8Unorm;
   d.outputTextureFormat = MTLPixelFormatBGRA8Unorm;
   d.colorProcessingMode = MTLFXSpatialScalerColorProcessingModePerceptual;
   g_scaler = [d newSpatialScalerWithDevice:g_device];
   if (!g_scaler)
      return false;
   g_scalerInW = inW;
   g_scalerInH = inH;
   g_scalerOutW = outW;
   g_scalerOutH = outH;
   return true;
}

} // namespace

extern "C" int GlMetalFXAvailable(void)
{
   if (g_failed)
      return 0;
   if (!g_device) {
      if (@available(macOS 13.0, *)) {
         g_device = MTLCreateSystemDefaultDevice();
         if (!g_device || ![MTLFXSpatialScalerDescriptor supportsDevice:g_device]) {
            g_device = nil;
            g_failed = true;
            return 0;
         }
         g_queue = [g_device newCommandQueue];
      } else {
         g_failed = true;
         return 0;
      }
   }
   return g_queue != nil;
}

// The 3D view in readFbo (inW x inH) scaled up by MetalFX into drawFbo's
// (0, 0, outW, outH) -- the current OpenGL context's. 0 if it could not be
// (the caller scales it as before).
extern "C" int GlMetalFXUpscale(unsigned readFbo, int inW, int inH, unsigned drawFbo, int outW, int outH)
{
   if (!GlMetalFXAvailable() || inW <= 0 || inH <= 0 || outW <= 0 || outH <= 0)
      return 0;
   @autoreleasepool {
      if (!ensure_surface(g_in, inW, inH, MTLTextureUsageShaderRead) ||
          !ensure_surface(g_out, outW, outH, MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite |
                                                  MTLTextureUsageRenderTarget) ||
          !ensure_scaler(inW, inH, outW, outH)) {
         fprintf(stderr, "OpenGL: MetalFX's upscaler could not be set up; scaled up as before\n");
         free_surface(g_in);
         free_surface(g_out);
         g_scaler = nil;
         g_failed = true;
         return 0;
      }
      // the view into the input surface
      glBindFramebuffer(GL_READ_FRAMEBUFFER, readFbo);
      glBindFramebuffer(GL_DRAW_FRAMEBUFFER, g_in.fbo);
      glBlitFramebuffer(0, 0, inW, inH, 0, 0, inW, inH, GL_COLOR_BUFFER_BIT, GL_NEAREST);
      // (OpenGL done with it before Metal reads it)
      glFinish();
      id<MTLCommandBuffer> cb = [g_queue commandBuffer];
      g_scaler.colorTexture = g_in.mtl;
      g_scaler.outputTexture = g_out.mtl;
      [g_scaler encodeToCommandBuffer:cb];
      [cb commit];
      [cb waitUntilCompleted];
      if (cb.status != MTLCommandBufferStatusCompleted)
         return 0;
      // the scaled picture onto the screen's
      glBindFramebuffer(GL_READ_FRAMEBUFFER, g_out.fbo);
      glBindFramebuffer(GL_DRAW_FRAMEBUFFER, drawFbo);
      glBlitFramebuffer(0, 0, outW, outH, 0, 0, outW, outH, GL_COLOR_BUFFER_BIT, GL_NEAREST);
   }
   return 1;
}
