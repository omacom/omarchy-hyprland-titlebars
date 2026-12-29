#pragma once

#define WLR_USE_UNSTABLE

#include <algorithm>
#include <map>
#include <vector>
#include <hyprland/src/render/decorations/IHyprWindowDecoration.hpp>
#include <hyprland/src/render/OpenGL.hpp>
#include <hyprland/src/render/gl/GLTexture.hpp>
#include <hyprland/src/devices/IPointer.hpp>
#include <hyprland/src/devices/ITouch.hpp>
#include <hyprland/src/desktop/rule/windowRule/WindowRule.hpp>
#include <hyprland/src/helpers/AnimatedVariable.hpp>
#include <hyprland/src/helpers/time/Time.hpp>
#include <hyprland/src/helpers/signal/Signal.hpp>
#include "globals.hpp"

#define private public
#include <hyprland/src/managers/input/InputManager.hpp>
#undef private

namespace Event {
struct SCallbackInfo;
}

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
  // Whether the title was last drawn for a focused window.
  bool m_bTitleFocused = false;
  bool m_bLastEnabledState = false;
  bool m_bWindowHasFocus = false;
  std::optional<CHyprColor> m_bForcedBarColor;
  std::optional<CHyprColor> m_bForcedTitleColor;

  Time::steady_tp m_lastMouseDown{};

  PHLANIMVAR<CHyprColor> m_cRealBarColor;

  Vector2D cursorRelativeToBar();

  void renderPass(Render::CRenderContext &ctx, PHLMONITOR, float const &a);
  void squareTopCorners(Render::CRenderContext &ctx, PHLMONITOR pMonitor, float a, double rounding);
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
  void onMouseMove(Vector2D coords);
  void onTouchMove(Event::SCallbackInfo &info, ITouch::SMotionEvent e);

  void endTouchDrag();
  void handleDownEvent(Event::SCallbackInfo &info, std::optional<ITouch::SDownEvent> touchEvent);
  void handleUpEvent(Event::SCallbackInfo &info);
  std::string topEdgeShapeAt(PHLWINDOW window, const Vector2D &coords);
  bool startTopEdgeResize(Event::SCallbackInfo &info, PHLWINDOW window, const Vector2D &coords);
  void updateTopEdgeCursor();
  void clearTopEdgeCursor();
  void handleMovement();
  void keepTitlebarReachable();
  // Logical pixels, from the bar's edge on the button's own side.
  struct SButtonSpot {
    bool right = true;
    float offset = 0;
    float size = 0;

    // The button's left edge in a bar of this width, which is already scaled.
    double x(double barWidth, float scale) const { return right ? barWidth - (offset + size) * scale : offset * scale; }
  };

  struct SButtonLayout {
    // In the order the buttons were added, as far as they fit.
    std::vector<SButtonSpot> visible;
    float barWidth = 0;
    float leftRoom = 0;
    float rightRoom = 0;

    // What the buttons leave a title without: both sides, and for a centered
    // one the wider side twice.
    float titleRoom(bool leftAligned) const { return leftAligned ? leftRoom + rightRoom : std::max(leftRoom, rightRoom) * 2; }
  };

  SButtonLayout buttonLayout();
  int buttonAt(const SButtonLayout &layout, const Vector2D &coords);
  bool doButtonPress(const Vector2D &coords);

  CBox assignedBoxGlobal();

  CHyprSignalListener m_pMouseButtonCallback;
  CHyprSignalListener m_pTouchDownCallback;
  CHyprSignalListener m_pTouchUpCallback;

  CHyprSignalListener m_pTouchMoveCallback;
  CHyprSignalListener m_pMouseMoveCallback;

  std::string m_szLastTitle;
  std::string m_topEdgeShape;

  bool m_bDraggingThis = false;
  bool m_bTouchEv = false;
  bool m_bDragPending = false;
  bool m_bCancelledDown = false;
  int m_touchId = 0;

  // A touch drag floats and pins its window, so it can be carried between
  // workspaces. Only what the drag changed is put back when it ends.
  bool m_bTouchFloated = false;
  bool m_bTouchPinned = false;

  // store hover state for buttons as a bitfield
  unsigned int m_iButtonHoverState = 0;

  // for dynamic updates
  int m_iLastHeight = 0;

  friend class COmarchyFloatingBarPassElement;
};
