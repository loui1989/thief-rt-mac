// KEX's own form widgets, which their option pages are made of:
// <kex_checkbox>, <kex_carousel>, <kex_range>, <kex_select> -- each with a
// "value" attribute that data-value binds, a "change" event when the player
// changes it, and the inner parts their style sheets draw (carouselvalue,
// rangetrack/rangethumb, selectvalue, ...).
#include "kexui.h"
#include "kexui_internal.h"

#include <RmlUi/Core.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace kexui {

namespace {

bool same_value(const Rml::String &a, const Rml::String &b)
{
   if (a == b)
      return true;
   char *ea = nullptr, *eb = nullptr;
   const double da = strtod(a.c_str(), &ea), db = strtod(b.c_str(), &eb);
   return ea != a.c_str() && eb != b.c_str() && !*ea && !*eb && std::fabs(da - db) < 1e-6;
}

void send_change(Rml::Element *e, const Rml::String &value)
{
   e->SetAttribute("value", value);
   Rml::Dictionary params;
   params["value"] = Rml::Variant(value);
   e->DispatchEvent(Rml::EventId::Change, params);
}

bool is_key(Rml::Event &event, Rml::Input::KeyIdentifier k)
{
   return event.GetId() == Rml::EventId::Keydown &&
          event.GetParameter<int>("key_identifier", 0) == int(k);
}

// ---- <kex_checkbox unchecked="0" checked="1" value="..."> -------------------

class KexCheckbox : public Rml::Element
{
public:
   explicit KexCheckbox(const Rml::String &tag) : Rml::Element(tag) {}

protected:
   void OnAttributeChange(const Rml::ElementAttributes &changed) override
   {
      Rml::Element::OnAttributeChange(changed);
      if (changed.count("value") || changed.count("checked"))
         SetPseudoClass("checked", IsOn());
   }
   void ProcessDefaultAction(Rml::Event &event) override
   {
      Rml::Element::ProcessDefaultAction(event);
      if (event == Rml::EventId::Click || is_key(event, Rml::Input::KI_SPACE))
         send_change(this, IsOn() ? GetAttribute<Rml::String>("unchecked", "0")
                                  : GetAttribute<Rml::String>("checked", "1"));
   }

private:
   bool IsOn() const
   {
      return same_value(GetAttribute<Rml::String>("value", ""), GetAttribute<Rml::String>("checked", "1"));
   }
};

// ---- choosers: <kex_carousel> and <kex_select>, of <option value> children --

class KexChooser : public Rml::Element
{
public:
   KexChooser(const Rml::String &tag, bool carousel) : Rml::Element(tag), m_carousel(carousel) {}

protected:
   void OnUpdate() override
   {
      Rml::Element::OnUpdate();
      Build();
   }
   void OnAttributeChange(const Rml::ElementAttributes &changed) override
   {
      Rml::Element::OnAttributeChange(changed);
      if (changed.count("value"))
         m_shown = Rml::String("\x01");   // (shown again at the next update)
   }
   void ProcessDefaultAction(Rml::Event &event) override
   {
      Rml::Element::ProcessDefaultAction(event);
      if (event == Rml::EventId::Click) {
         Rml::Element *t = event.GetTargetElement();
         Step(t && t->GetTagName() == "carouselarrowdec" ? -1 : 1);
      } else if (is_key(event, Rml::Input::KI_LEFT))
         Step(-1);
      else if (is_key(event, Rml::Input::KI_RIGHT))
         Step(1);
   }

private:
   std::vector<Rml::Element *> Options()
   {
      std::vector<Rml::Element *> o;
      for (int i = 0; i < GetNumChildren(); ++i) {
         Rml::Element *c = GetChild(i);
         if (c->GetTagName() == "option" && !c->HasAttribute("data-for"))
            o.push_back(c);
      }
      return o;
   }
   int Current(const std::vector<Rml::Element *> &o)
   {
      const Rml::String v = GetAttribute<Rml::String>("value", "");
      for (size_t i = 0; i < o.size(); ++i)
         if (same_value(o[i]->GetAttribute<Rml::String>("value", ""), v))
            return int(i);
      return -1;
   }
   void Step(int dir)
   {
      const std::vector<Rml::Element *> o = Options();
      if (o.empty())
         return;
      int i = Current(o);
      i = i < 0 ? 0 : (i + dir + int(o.size())) % int(o.size());
      send_change(this, o[size_t(i)]->GetAttribute<Rml::String>("value", ""));
   }
   void Build()
   {
      if (!m_built) {
         m_built = true;
         if (m_carousel) {
            AppendChild(Rml::Factory::InstanceElement(this, "*", "carouselarrowdec", Rml::XMLAttributes()));
            m_value = AppendChild(Rml::Factory::InstanceElement(this, "*", "carouselvalue", Rml::XMLAttributes()));
            m_pips = AppendChild(Rml::Factory::InstanceElement(this, "*", "carouselpips", Rml::XMLAttributes()));
            AppendChild(Rml::Factory::InstanceElement(this, "*", "carouselarrowinc", Rml::XMLAttributes()));
         } else
            m_value = AppendChild(Rml::Factory::InstanceElement(this, "*", "selectvalue", Rml::XMLAttributes()));
      }
      const std::vector<Rml::Element *> o = Options();
      for (Rml::Element *e : o)
         if (e->GetProperty<int>("display") != int(Rml::Style::Display::None))
            e->SetProperty(Rml::PropertyId::Display, Rml::Property(Rml::Style::Display::None));
      const int cur = Current(o);
      const Rml::String text = cur >= 0 ? o[size_t(cur)]->GetInnerRML() : Rml::String();
      if (text == m_shown && int(o.size()) == m_count)
         return;
      m_shown = text;
      m_count = int(o.size());
      if (m_value)
         m_value->SetInnerRML(text);
      if (m_pips) {
         while (m_pips->GetNumChildren() > m_count)
            m_pips->RemoveChild(m_pips->GetLastChild());
         while (m_pips->GetNumChildren() < m_count)
            m_pips->AppendChild(Rml::Factory::InstanceElement(m_pips, "*", "carouselpip", Rml::XMLAttributes()));
         for (int i = 0; i < m_count; ++i)
            m_pips->GetChild(i)->SetClass("checked", i == cur);
      }
   }

   bool m_carousel;
   bool m_built = false;
   Rml::Element *m_value = nullptr, *m_pips = nullptr;
   Rml::String m_shown = "\x01";
   int m_count = -1;
};

class KexCarousel : public KexChooser
{
public:
   explicit KexCarousel(const Rml::String &tag) : KexChooser(tag, true) {}
};

class KexSelect : public KexChooser
{
public:
   explicit KexSelect(const Rml::String &tag) : KexChooser(tag, false) {}
};

// ---- <kex_range min max step value> -------------------------------------------

class KexRange : public Rml::Element
{
public:
   explicit KexRange(const Rml::String &tag) : Rml::Element(tag) {}

protected:
   void OnUpdate() override
   {
      Rml::Element::OnUpdate();
      if (!m_track) {
         m_track = AppendChild(Rml::Factory::InstanceElement(this, "*", "rangetrack", Rml::XMLAttributes()));
         m_thumb = m_track->AppendChild(Rml::Factory::InstanceElement(m_track, "*", "rangethumb", Rml::XMLAttributes()));
         m_thumb->SetProperty(Rml::PropertyId::Position, Rml::Property(Rml::Style::Position::Absolute));
         m_thumb->SetProperty(Rml::PropertyId::Top, Rml::Property(0.0f, Rml::Unit::PX));
      }
      const float f = Fraction();
      if (std::fabs(f - m_shownFraction) > 1e-5f) {
         m_shownFraction = f;
         m_thumb->SetProperty(Rml::PropertyId::Left, Rml::Property(f * 100.0f, Rml::Unit::PERCENT));
      }
   }
   void ProcessDefaultAction(Rml::Event &event) override
   {
      Rml::Element::ProcessDefaultAction(event);
      switch (event.GetId()) {
         case Rml::EventId::Mousedown:
            m_dragging = true;
            FromMouse(event.GetParameter<float>("mouse_x", 0.0f));
            break;
         case Rml::EventId::Mousemove:
            if (m_dragging)
               FromMouse(event.GetParameter<float>("mouse_x", 0.0f));
            break;
         case Rml::EventId::Mouseup:
         case Rml::EventId::Mouseout:
            m_dragging = false;
            break;
         case Rml::EventId::Keydown:
            if (is_key(event, Rml::Input::KI_LEFT))
               Set(Value() - Step());
            else if (is_key(event, Rml::Input::KI_RIGHT))
               Set(Value() + Step());
            break;
         default:
            break;
      }
   }

private:
   float Min() const { return GetAttribute<float>("min", 0.0f); }
   float Max() const { return GetAttribute<float>("max", 1.0f); }
   float Step() const { return std::max(1e-4f, GetAttribute<float>("step", 0.01f)); }
   float Value() const { return float(atof(GetAttribute<Rml::String>("value", "0").c_str())); }
   float Fraction() const
   {
      const float span = Max() - Min();
      return span > 0 ? std::clamp((Value() - Min()) / span, 0.0f, 1.0f) : 0.0f;
   }
   void FromMouse(float mx)
   {
      Rml::Element *t = m_track ? m_track : this;
      const float x0 = t->GetAbsoluteLeft() + t->GetClientLeft(), w = t->GetClientWidth();
      if (w <= 0)
         return;
      Set(Min() + std::clamp((mx - x0) / w, 0.0f, 1.0f) * (Max() - Min()));
   }
   void Set(float v)
   {
      const float step = Step();
      v = Min() + std::round((v - Min()) / step) * step;
      v = std::clamp(v, Min(), Max());
      // (as many decimals as the step has)
      int decimals = 0;
      for (float s = step; decimals < 4 && std::fabs(s - std::round(s)) > 1e-4f; s *= 10.0f)
         ++decimals;
      char buf[32];
      snprintf(buf, sizeof(buf), "%.*f", decimals, double(v));
      if (!same_value(buf, GetAttribute<Rml::String>("value", "")))
         send_change(this, buf);
   }

   Rml::Element *m_track = nullptr, *m_thumb = nullptr;
   float m_shownFraction = -1.0f;
   bool m_dragging = false;
};

// ---- <kex_portrow row="N">: one of the renderer's own settings -------------

} // namespace
int PortRows();
const char *PortValue(int row);
void PortChange(int row, int dir);
void RequestReload();
namespace {

class KexPortRow : public Rml::Element
{
public:
   explicit KexPortRow(const Rml::String &tag) : Rml::Element(tag) {}

protected:
   void OnUpdate() override
   {
      Rml::Element::OnUpdate();
      if (!m_value) {
         SetProperty(Rml::PropertyId::TabIndex, Rml::Property(Rml::Style::TabIndex::Auto));
         AppendChild(Rml::Factory::InstanceElement(this, "*", "carouselarrowdec", Rml::XMLAttributes()));
         m_value = AppendChild(Rml::Factory::InstanceElement(this, "*", "carouselvalue", Rml::XMLAttributes()));
         AppendChild(Rml::Factory::InstanceElement(this, "*", "carouselarrowinc", Rml::XMLAttributes()));
      }
      const Rml::String text = PortValue(GetAttribute<int>("row", 0));
      if (text != m_shown) {
         m_shown = text;
         Rml::String esc;
         for (char c : text)
            esc += c == '<' ? Rml::String("&lt;") : c == '&' ? Rml::String("&amp;") : Rml::String(1, c);
         m_value->SetInnerRML(esc);
      }
   }
   void ProcessDefaultAction(Rml::Event &event) override
   {
      Rml::Element::ProcessDefaultAction(event);
      int dir = 0;
      if (event == Rml::EventId::Click) {
         Rml::Element *t = event.GetTargetElement();
         dir = t && t->GetTagName() == "carouselarrowdec" ? -1 : 1;
      } else if (is_key(event, Rml::Input::KI_LEFT))
         dir = -1;
      else if (is_key(event, Rml::Input::KI_RIGHT))
         dir = 1;
      if (!dir)
         return;
      const int before = PortRows();
      PortChange(GetAttribute<int>("row", 0), dir);
      m_shown = "\x01";
      if (PortRows() != before)
         RequestReload();   // (more rows, or fewer: the page made again)
   }

private:
   Rml::Element *m_value = nullptr;
   Rml::String m_shown = "\x01";
};

Rml::ElementInstancerGeneric<KexPortRow> g_portrow;
Rml::ElementInstancerGeneric<KexCheckbox> g_checkbox;
Rml::ElementInstancerGeneric<KexCarousel> g_carousel;
Rml::ElementInstancerGeneric<KexSelect> g_select;
Rml::ElementInstancerGeneric<KexRange> g_range;

} // namespace

void RegisterWidgets()
{
   RegisterMovieElement();
   RegisterBindElement();
   Rml::Factory::RegisterElementInstancer("kex_checkbox", &g_checkbox);
   Rml::Factory::RegisterElementInstancer("kex_carousel", &g_carousel);
   Rml::Factory::RegisterElementInstancer("kex_select", &g_select);
   Rml::Factory::RegisterElementInstancer("kex_range", &g_range);
   Rml::Factory::RegisterElementInstancer("kex_portrow", &g_portrow);
}

} // namespace kexui
