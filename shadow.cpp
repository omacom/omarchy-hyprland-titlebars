#include "shadow.hpp"
#include "barDeco.hpp"

#include <hyprland/src/render/Context.hpp>
#include <hyprland/src/render/OpenGL.hpp>

using namespace Render::GL;

// A shadow is drawn over whatever the damage covers, less the window's surface,
// so the bar's area comes out of the damage too while it draws. Both of
// Hyprland's overloads are hooked, in case one doesn't call through the other.
static CFunctionHook *g_pShadowHook1 = nullptr;
static CFunctionHook *g_pShadowHook2 = nullptr;

template <typename F>
static void withoutBarUnderShadow(Render::CRenderContext &ctx, const Render::SWindowRenderPresentation &presentation, F &&draw) {
  const auto PWINDOW = ctx.m_data.currentWindow.lock();
  CRegion cut;
  if (PWINDOW && g_pOmarchyFloatingGlobalState)
    for (const auto &bar : g_pOmarchyFloatingGlobalState->bars)
      if (const auto BAR = bar.lock(); BAR && BAR->getOwner() == PWINDOW)
        cut.add(BAR->shadowCutout(ctx, presentation));

  if (cut.empty()) {
    draw();
    return;
  }

  const CRegion DAMAGE = ctx.m_data.damage;
  ctx.m_data.damage.subtract(cut);
  draw();
  ctx.m_data.damage = DAMAGE;
}

using shadow1 = void (*)(CHyprOpenGLImpl *, Render::CRenderContext &, const CBox &, int, float, int, const Config::CGradientValueData &, float,
                         const Render::SWindowRenderPresentation &);
using shadow2 = void (*)(CHyprOpenGLImpl *, Render::CRenderContext &, const CBox &, int, float, int, const Config::CGradientValueData &,
                         const Config::CGradientValueData &, float, float, const Render::SWindowRenderPresentation &);

static void hkShadow1(CHyprOpenGLImpl *self, Render::CRenderContext &ctx, const CBox &box, int round, float roundingPower, int range,
                      const Config::CGradientValueData &grad, float a, const Render::SWindowRenderPresentation &presentation) {
  withoutBarUnderShadow(ctx, presentation,
                        [&] { ((shadow1)g_pShadowHook1->m_original)(self, ctx, box, round, roundingPower, range, grad, a, presentation); });
}

static void hkShadow2(CHyprOpenGLImpl *self, Render::CRenderContext &ctx, const CBox &box, int round, float roundingPower, int range,
                      const Config::CGradientValueData &grad1, const Config::CGradientValueData &grad2, float lerp, float a,
                      const Render::SWindowRenderPresentation &presentation) {
  withoutBarUnderShadow(ctx, presentation, [&] {
    ((shadow2)g_pShadowHook2->m_original)(self, ctx, box, round, roundingPower, range, grad1, grad2, lerp, a, presentation);
  });
}

bool omarchyHookShadows(HANDLE handle) {
  for (const auto &match : HyprlandAPI::findFunctionsByName(handle, "renderRoundedShadow")) {
    if (match.demangled.find("CHyprOpenGLImpl::renderRoundedShadow") == std::string::npos)
      continue;
    const bool TWO = match.demangled.find("CGradientValueData const&, Config::CGradientValueData const&") != std::string::npos;
    auto     &hook = TWO ? g_pShadowHook2 : g_pShadowHook1;
    if (hook)
      continue;
    hook = HyprlandAPI::createFunctionHook(handle, match.address, TWO ? (void *)&hkShadow2 : (void *)&hkShadow1);
    if (hook && !hook->hook()) {
      HyprlandAPI::removeFunctionHook(handle, hook);
      hook = nullptr;
    }
  }
  return g_pShadowHook1 || g_pShadowHook2;
}

void omarchyUnhookShadows(HANDLE handle) {
  for (auto *slot : {&g_pShadowHook1, &g_pShadowHook2}) {
    if (!*slot)
      continue;
    HyprlandAPI::removeFunctionHook(handle, *slot);
    *slot = nullptr;
  }
}
