#pragma once
#include <hyprland/src/helpers/memory/Memory.hpp>
#include <hyprland/src/render/pass/PassElement.hpp>

class COmarchyFloatingHyprBar;

class COmarchyFloatingBarPassElement : public IPassElement {
public:
  struct SBarData {
    WP<COmarchyFloatingHyprBar> deco;
    float a = 1.F;
    // The window's fade alone, without its opacity, which its blur is drawn at.
    float fadeA = 1.F;
  };

  COmarchyFloatingBarPassElement(const SBarData &data_);
  virtual ~COmarchyFloatingBarPassElement() = default;

  virtual std::vector<UP<IPassElement>> draw(Render::CRenderContext &ctx) override;
  virtual bool needsLiveBlur(Render::CRenderContext &) override;
  virtual bool needsPrecomputeBlur(Render::CRenderContext &) override;
  virtual std::optional<CBox> boundingBox(Render::CRenderContext &ctx) override;

  virtual const char *passName() override { return "COmarchyFloatingBarPassElement"; }

  virtual ePassElementType type() override { return EK_CUSTOM; }

private:
  SBarData data;
};
