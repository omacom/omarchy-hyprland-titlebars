#pragma once

#define WLR_USE_UNSTABLE

#include <hyprland/src/render/decorations/IHyprWindowDecoration.hpp>
#include <hyprland/src/render/pass/PassElement.hpp>
#include "globals.hpp"

// A picture frame around a window and its titlebar, drawn from one image cut in
// nine: its corners stay as they are and its edges repeat between them.
class COmarchyFloatingFrame : public IHyprWindowDecoration {
public:
  COmarchyFloatingFrame(PHLWINDOW);
  virtual ~COmarchyFloatingFrame();

  virtual SDecorationPositioningInfo getPositioningInfo();
  virtual void onPositioningReply(const SDecorationPositioningReply &reply);
  virtual void draw(Render::CRenderContext &ctx, PHLMONITOR monitor, const float &a, const Render::SWindowRenderPresentation &presentation);
  virtual eDecorationType getDecorationType() { return DECORATION_CUSTOM; }
  virtual void updateWindow(PHLWINDOW);
  virtual void damageEntire();
  virtual eDecorationLayer getDecorationLayer() { return DECORATION_LAYER_UNDER; }
  virtual uint64_t getDecorationFlags() { return DECORATION_ALLOWS_MOUSE_INPUT | DECORATION_PART_OF_MAIN_WINDOW; }
  virtual std::string getDisplayName() { return "OmarchyFrame"; }

  PHLWINDOW getOwner() { return m_pWindow.lock(); }
  void refresh();
  void renderPass(Render::CRenderContext &ctx, PHLMONITOR monitor, float a);
  CBox boxGlobal();

  WP<COmarchyFloatingFrame> m_self;

private:
  // Logical pixels, 0 for a window without a frame.
  int size();

  PHLWINDOWREF m_pWindow;
  CBox m_bAssignedBox;
  int m_iLastSize = 0;
};

class COmarchyFloatingFramePassElement : public IPassElement {
public:
  COmarchyFloatingFramePassElement(WP<COmarchyFloatingFrame> deco, float a) : m_deco(deco), m_a(a) {}
  virtual ~COmarchyFloatingFramePassElement() = default;

  virtual std::vector<UP<IPassElement>> draw(Render::CRenderContext &ctx) override;
  virtual bool needsLiveBlur(Render::CRenderContext &) override { return false; }
  virtual bool needsPrecomputeBlur(Render::CRenderContext &) override { return false; }
  virtual std::optional<CBox> boundingBox(Render::CRenderContext &ctx) override;
  virtual const char *passName() override { return "COmarchyFloatingFramePassElement"; }
  virtual ePassElementType type() override { return EK_CUSTOM; }

private:
  WP<COmarchyFloatingFrame> m_deco;
  float m_a;
};
