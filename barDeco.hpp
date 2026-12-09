#pragma once

#define WLR_USE_UNSTABLE

#include <map>
#include <hyprland/src/render/decorations/IHyprWindowDecoration.hpp>
#include <hyprland/src/render/OpenGL.hpp>
#include <hyprland/src/render/gl/GLTexture.hpp>
#include <hyprland/src/devices/IPointer.hpp>
#include <hyprland/src/devices/ITouch.hpp>
#include <hyprland/src/desktop/rule/windowRule/WindowRule.hpp>
#include <hyprland/src/helpers/AnimatedVariable.hpp>
#include <hyprland/src/helpers/time/Time.hpp>
#include <hyprland/src/helpers/signal/Signal.hpp>
#include <hyprland/src/managers/eventLoop/EventLoopManager.hpp>
#include "globals.hpp"

#define private public
#include <hyprland/src/managers/input/InputManager.hpp>
#undef private

namespace Event {
struct SCallbackInfo;
}
// Called from the single global mouse-move listener (main.cpp). Computes the
// one hit-test shared by every bar for that event (when any bar tracks the
// pointer) and fans out to all bars.
void omarchyOnMouseMoveGlobal();

class COmarchyFloatingHyprBar : public IHyprWindowDecoration {
public:
  COmarchyFloatingHyprBar(PHLWINDOW);
  virtual ~COmarchyFloatingHyprBar();

  virtual SDecorationPositioningInfo getPositioningInfo();

  virtual void onPositioningReply(const SDecorationPositioningReply &reply);

  virtual void draw(Render::CRenderContext &ctx, PHLMONITOR monitor, const float &a, const Render::SWindowRenderPresentation &presentation);

  virtual eDecorationType getDecorationType();

  virtual void updateWindow(PHLWINDOW);

  virtual void damageEntire();

  virtual eDecorationLayer getDecorationLayer();

  virtual uint64_t getDecorationFlags();


  virtual std::string getDisplayName();

  PHLWINDOW getOwner();

  void updateRules();
  void onConfigReloaded();

  WP<COmarchyFloatingHyprBar> m_self;
  eHyprBarMode combinedMode() const;
  bool isEffectivelyShown() const;
  void updateFocus(PHLWINDOW activeWindow);
  void applyActiveResize(bool shown);
  void refreshShownState();
  // Event entry point, also called by the global omarchyOnMouseMoveGlobal().
  void onMouseMove(Vector2D coords);
  // True while a titlebar press may become a drag, or a drag is active.
  // During an active drag the bar's visibility is pinned and pointer tracking
  // is unnecessary.
  bool isDragging() const { return m_bDraggingThis || m_bDragPending; }

private:
  SBoxExtents m_seExtents;

  PHLWINDOWREF m_pWindow;

  CBox m_bAssignedBox;

  SP<Render::ITexture> m_pTextTex;
  // Title textures keyed by monitor scale x100; see renderPass().
  std::map<int, SP<Render::ITexture>> m_titleTexByScale;
  // The app's icon, drawn before the title: its file, and a texture per
  // monitor scale as for the title. A file that would not load keeps an empty
  // texture, so it is tried once.
  std::string m_szIcon;
  std::map<int, SP<Render::ITexture>> m_iconTexByScale;

  bool m_bWindowSizeChanged = false;
  bool m_hidden = false;
  // The no_bar rule is "csd": no bar while the window decorates itself.
  bool m_bFollowsDecorationMode = false;
  bool m_bWantsServerDecorations = false;
  bool m_bTitleColorChanged = false;
  bool m_bLastEnabledState = false;
  bool m_focused = false;
  bool m_bFloatResizedForBar = false;
  bool m_bWindowHasFocus = false;
  std::optional<CHyprColor> m_bForcedBarColor;
  std::optional<CHyprColor> m_bForcedTitleColor;

  Time::steady_tp m_lastMouseDown{};

  PHLANIMVAR<CHyprColor> m_cRealBarColor;

  Vector2D cursorRelativeToBar();
  CBox barBand() const;
  CBox hoverRegion() const;
  bool isPointerOver() const;
  bool isPointerOverBar() const;
  bool withinProximity() const;
  void applyShownGeometry();
  void applyShownStateChange();
  void updateHover();
  double proximityDistance() const;

  void renderPass(Render::CRenderContext &ctx, PHLMONITOR, float const &a);
  void renderBarTitle(const Vector2D &bufferSize, const float scale);
  SP<Render::ITexture> iconTexture(const float scale);
  float iconSize();
  float iconSpace();
  void renderBarButtons(Render::CRenderContext &ctx, CBox *barBox, const float scale, const float a);
  void renderBarButtonsText(Render::CRenderContext &ctx, CBox *barBox, const float scale, const float a);
  void damageOnButtonHover();

  bool inputIsValid();
  void onMouseButton(Event::SCallbackInfo &info, IPointer::SButtonEvent e);
  void onTouchDown(Event::SCallbackInfo &info, ITouch::SDownEvent e);
  void onTouchUp(Event::SCallbackInfo &info, ITouch::SUpEvent e);
  void onTouchMove(Event::SCallbackInfo &info, ITouch::SMotionEvent e);

  void handleDownEvent(Event::SCallbackInfo &info, std::optional<ITouch::SDownEvent> touchEvent);
  void handleUpEvent(Event::SCallbackInfo &info);
  std::string topEdgeShapeAt(PHLWINDOW window, const Vector2D &coords);
  bool startTopEdgeResize(Event::SCallbackInfo &info, PHLWINDOW window, const Vector2D &coords);
  void updateTopEdgeCursor();
  void clearTopEdgeCursor();
  void handleMovement();
  void keepTitlebarReachable();
  void restoreDragSettings();
  bool doButtonPress(Config::INTEGER barPadding, Config::INTEGER barButtonPadding, Config::INTEGER barHeight, Vector2D COORDS, bool BUTTONSRIGHT);

  CBox assignedBoxGlobal() const;

  CHyprSignalListener m_pMouseButtonCallback;
  CHyprSignalListener m_pTouchDownCallback;
  CHyprSignalListener m_pTouchUpCallback;

  CHyprSignalListener m_pTouchMoveCallback;
  CHyprSignalListener m_pFocusCallback;

  std::string m_szLastTitle;
  // Filtered button width used when the title texture was built; a change
  // (e.g. a tag flip hiding/showing the minimize button) invalidates it.
  float m_fCachedTitleButtonsWidth = -1.f;
  std::string m_topEdgeShape;

  bool m_bDraggingThis = false;
  bool m_bTouchEv = false;
  bool m_bDragPending = false;
  bool m_bCancelledDown = false;
  // Floating state captured at press time, before Hyprland's native drag
  // temporarily floats a tiled window; the visibility decision uses it for
  // the whole drag so the transient float can't hide the bar.
  std::optional<bool> m_dragStartFloating;
  int m_touchId = 0;
  // Vertical grab point inside the titlebar (0 = bar top) captured at press;
  // used by the floating restore placement in handleMovement to keep the grab
  // under the cursor. Tiled restores do not use it: they rely on Hyprland's
  // native un-fullscreen + hotspot remap instead.
  double m_grabOffsetY = 0;
  // A TILED drag temporarily disables binds:drag_center_window so the native
  // move-drag keeps the grabbed point under the cursor instead of centering;
  // the option is restored on release. This is intentionally never touched for
  // floating windows (they keep Hyprland's native centering/remap), and never
  // combined with floating a tiled window.
  bool m_bDragCenterOverridden = false;
  bool m_prevDragCenter = true;

  // store hover state for buttons as a bitfield
  unsigned int m_iButtonHoverState = 0;

  // for dynamic updates
  int m_iLastHeight = 0;

  size_t getVisibleButtonCount(Config::INTEGER barButtonPadding, Config::INTEGER barPadding, const Vector2D &bufferSize, const float scale);

  friend class COmarchyFloatingBarPassElement;
};
