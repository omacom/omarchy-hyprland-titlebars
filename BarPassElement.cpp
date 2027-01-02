#include "BarPassElement.hpp"
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/desktop/view/window/WindowPresentation.hpp>
#include <hyprland/src/render/OpenGL.hpp>
#include <hyprland/src/render/Renderer.hpp>
#include "barDeco.hpp"

using namespace Render::GL;

COmarchyFloatingBarPassElement::COmarchyFloatingBarPassElement(const COmarchyFloatingBarPassElement::SBarData &data_) : data(data_) { ; }

std::vector<UP<IPassElement>> COmarchyFloatingBarPassElement::draw(Render::CRenderContext &ctx) {
  const auto deco = data.deco.lock();
  const auto monitor = ctx.m_data.pMonitor.lock();
  if (!deco || !monitor)
    return {};

  deco->renderPass(ctx, monitor, data.a, data.fadeA);
  return {};
}

bool COmarchyFloatingBarPassElement::needsLiveBlur(Render::CRenderContext &ctx) {
  if (ctx.m_renderingSnapshot || !g_pOmarchyFloatingGlobalState)
    return false;

  const auto deco = data.deco.lock();
  if (!deco || !ctx.m_data.pMonitor.lock())
    return false;

  // The color the bar draws in (focus, forced color and its animation), so
  // this agrees with renderPass on whether the bar blurs.
  CHyprColor color = deco->m_cRealBarColor ? deco->m_cRealBarColor->value()
                                           : deco->m_bForcedBarColor.value_or(CHyprColor{static_cast<uint64_t>(g_pOmarchyFloatingGlobalState->config.barColor->value())});
  color.a *= data.a;
  return deco->shouldBlur(color);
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
