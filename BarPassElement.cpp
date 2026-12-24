#include "BarPassElement.hpp"
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/desktop/view/window/WindowPresentation.hpp>
#include <hyprland/src/render/OpenGL.hpp>
#include <hyprland/src/render/Renderer.hpp>
#include "barDeco.hpp"

#include <algorithm>

using namespace Render::GL;

COmarchyFloatingBarPassElement::COmarchyFloatingBarPassElement(const COmarchyFloatingBarPassElement::SBarData &data_) : data(data_) { ; }

std::vector<UP<IPassElement>> COmarchyFloatingBarPassElement::draw(Render::CRenderContext &ctx) {
  const auto deco = data.deco.lock();
  const auto monitor = ctx.m_data.pMonitor.lock();
  if (!deco || !monitor)
    return {};

  deco->renderPass(ctx, monitor, data.a);
  return {};
}

bool COmarchyFloatingBarPassElement::needsLiveBlur(Render::CRenderContext &ctx) {
  if (ctx.m_renderingSnapshot || !g_pOmarchyFloatingGlobalState)
    return false;

  const auto deco = data.deco.lock();
  if (!deco || !ctx.m_data.pMonitor.lock())
    return false;

  static auto PENABLEBLURGLOBAL = CConfigValue<Config::BOOL>("decoration:blur:enabled");

  // The color the bar draws in (focus, forced color and its animation), so
  // this agrees with renderPass on whether the bar blurs.
  CHyprColor color = deco->m_cRealBarColor ? deco->m_cRealBarColor->value()
                                           : deco->m_bForcedBarColor.value_or(CHyprColor{static_cast<uint64_t>(g_pOmarchyFloatingGlobalState->config.barColor->value())});
  const bool GLASSY = deco->glassy();
  if (GLASSY)
    color.a *= std::clamp(g_pOmarchyFloatingGlobalState->config.glassOpacity->value(), 0.F, 1.F);
  color.a *= data.a;
  const bool SHOULDBLUR = (g_pOmarchyFloatingGlobalState->config.barBlur->value() || GLASSY) && *PENABLEBLURGLOBAL && !ctx.m_renderingSnapshot && color.a < 1.F;

  return SHOULDBLUR;
}

std::optional<CBox> COmarchyFloatingBarPassElement::boundingBox(Render::CRenderContext &ctx) {
  const auto deco = data.deco.lock();
  const auto monitor = ctx.m_data.pMonitor.lock();
  if (!deco || !monitor)
    return std::nullopt;

  CBox box = deco->assignedBoxGlobal();
  if (const auto window = deco->m_pWindow.lock())
    box.translate(window->presentation().floatingOffset());

  // Temporary fix: expand the bar bb a bit, otherwise occlusion gets too aggressive.
  return box.translate(-monitor->m_position).expand(10);
}

bool COmarchyFloatingBarPassElement::needsPrecomputeBlur(Render::CRenderContext &) { return false; }
