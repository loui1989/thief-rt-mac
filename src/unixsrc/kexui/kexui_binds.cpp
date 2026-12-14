// <shock2_bind label="$bind:x" command="+forward">: a control's keys in their
// Controls pages, and binding them -- the engine's own input binder does the
// work (drkkexui.cpp): it catches the next key or button, as the classic
// options did.
//   Enter or a click: bind another key   Backspace: its keys as they came
//   Delete: no keys                       Escape (while binding): never mind
#include "kexui.h"
#include "kexui_internal.h"

#include <RmlUi/Core.h>
#include <RmlUi/Lua.h>

extern "C" {
#include <lauxlib.h>
#include <lua.h>
}

#include <set>
#include <string>

namespace kexui {

namespace {

BindHooks g_hooks = {};
std::set<Rml::Element *> g_live;
Rml::Element *g_capturing = nullptr;

std::string escape(const std::string &in)
{
   std::string out;
   for (char c : in)
      out += c == '<' ? std::string("&lt;") : c == '&' ? std::string("&amp;") : std::string(1, c);
   return out;
}

class KexBind : public Rml::Element
{
public:
   explicit KexBind(const Rml::String &tag) : Rml::Element(tag) { g_live.insert(this); }
   ~KexBind() override
   {
      g_live.erase(this);
      if (g_capturing == this)
         g_capturing = nullptr;
   }
   void Refresh() { m_shown = "\x01"; }
   std::string Command() const { return GetAttribute<Rml::String>("command", ""); }
   bool Pad() const { return GetAttribute<Rml::String>("filter", "") == "gamepad"; }

protected:
   void OnUpdate() override
   {
      Rml::Element::OnUpdate();
      if (!m_keys) {
         SetProperty(Rml::PropertyId::TabIndex, Rml::Property(Rml::Style::TabIndex::Auto));
         Rml::Element *label =
            AppendChild(Rml::Factory::InstanceElement(this, "*", "shock2_bindlabel", Rml::XMLAttributes()));
         Rml::String text = GetAttribute<Rml::String>("label", "");
         if (Rml::GetSystemInterface())
            Rml::GetSystemInterface()->TranslateString(text, text);
         label->SetInnerRML(escape(text));
         m_keys = AppendChild(Rml::Factory::InstanceElement(this, "*", "shock2_bindbuttons", Rml::XMLAttributes()));
      }
      const std::string keys = g_hooks.keys ? g_hooks.keys(Command().c_str(), Pad()) : "";
      if (keys != m_shown) {
         m_shown = keys;
         std::string rml;
         size_t a = 0;
         while (a < keys.size()) {
            const size_t b = keys.find('\n', a);
            const std::string k = keys.substr(a, b == std::string::npos ? std::string::npos : b - a);
            if (!k.empty())
               rml += "<shock2_bindkey>" + escape(k) + "</shock2_bindkey> ";
            if (b == std::string::npos)
               break;
            a = b + 1;
         }
         if (rml.empty())
            rml = "<shock2_bindkey>-</shock2_bindkey>";
         m_keys->SetInnerRML(rml);
      }
   }

   void ProcessDefaultAction(Rml::Event &event) override
   {
      Rml::Element::ProcessDefaultAction(event);
      if (g_capturing)
         return;   // (the binder has the next key)
      if (event == Rml::EventId::Click) {
         Capture();
      } else if (event == Rml::EventId::Keydown) {
         const int key = event.GetParameter<int>("key_identifier", 0);
         if (key == Rml::Input::KI_RETURN || key == Rml::Input::KI_NUMPADENTER)
            Capture();
         else if (key == Rml::Input::KI_BACK && g_hooks.reset) {
            g_hooks.reset(Command().c_str(), Pad());
            Refresh();
         } else if (key == Rml::Input::KI_DELETE && g_hooks.clear) {
            g_hooks.clear(Command().c_str(), Pad());
            Refresh();
         }
      }
   }

private:
   void Capture()
   {
      if (!g_hooks.start)
         return;
      g_capturing = this;
      SetPseudoClass("editing", true);
      if (Rml::Context *c = GetContext())
         c->ActivateTheme("binding", true);
      g_hooks.start(Command().c_str(), Pad());
   }

   Rml::Element *m_keys = nullptr;
   std::string m_shown = "\x01";
};

Rml::ElementInstancerGeneric<KexBind> g_bind;

KexBind *focused_bind()
{
   Rml::Element *f = Context() ? Context()->GetFocusElement() : nullptr;
   for (; f; f = f->GetParentNode())
      if (f->GetTagName() == "shock2_bind")
         return static_cast<KexBind *>(f);
   return nullptr;
}

int binds_reset_focused(lua_State *)
{
   if (KexBind *b = focused_bind())
      if (g_hooks.reset) {
         g_hooks.reset(b->Command().c_str(), b->Pad());
         b->Refresh();
      }
   return 0;
}

int binds_clear_focused(lua_State *)
{
   if (KexBind *b = focused_bind())
      if (g_hooks.clear) {
         g_hooks.clear(b->Command().c_str(), b->Pad());
         b->Refresh();
      }
   return 0;
}

int binds_resetall(lua_State *)
{
   // every control on the page, its keys as they came
   for (Rml::Element *e : g_live) {
      KexBind *b = static_cast<KexBind *>(e);
      if (g_hooks.reset)
         g_hooks.reset(b->Command().c_str(), b->Pad());
      b->Refresh();
   }
   return 0;
}

} // namespace

void SetBindHooks(const BindHooks &hooks) { g_hooks = hooks; }

void BindCaptureDone()
{
   if (g_capturing) {
      g_capturing->SetPseudoClass("editing", false);
      g_capturing = nullptr;
   }
   if (Context())
      Context()->ActivateTheme("binding", false);
   for (Rml::Element *e : g_live)
      static_cast<KexBind *>(e)->Refresh();
}

bool BindCapturing() { return g_capturing != nullptr; }

void RegisterBindElement()
{
   Rml::Factory::RegisterElementInstancer("shock2_bind", &g_bind);
}

void RegisterBindFunctions()
{
   Register("shock2", "binds_resetall", binds_resetall);
   Register("shock2", "binds_reset_focused", binds_reset_focused);
   Register("shock2", "binds_clear_focused", binds_clear_focused);
}

} // namespace kexui
