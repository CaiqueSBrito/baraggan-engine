#include "case.hpp"
#include "../gameplay/devices.hpp"
#include "../platform/gamepad.hpp"
#include "../audio/audio.hpp"
#include "../app/settings.hpp"
#include "../ui/theme.hpp"
#include "../ui/game_art.hpp"
#include "../ui/field_sheet.hpp"
#include "../ui/weather_forecast.hpp"
#include "../world/weather.hpp"
#include <imgui.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <format>

namespace venn {
namespace {
struct Clock { int hour, minute; };

Clock clockAt(double seconds) {
    const int minute = int(std::fmod(seconds, 86400.) / 60.);
    return {minute / 60, minute % 60};
}

} // namespace

void Case::drawClock(double now) {
    const Weather* weather = systems_ ? systems_->weather : nullptr;
    FieldSheet s("Relógio###field_clock");
    using F = FieldSheet;
    const auto t = clockAt(now);
    const auto caption = watching() ? "DE VIGÍLIA" : "RELÓGIO DE PULSO";
    s.fill(s.left(),s.top(),s.right()-s.left(),s.bottom()-s.top(),IM_COL32(7,14,21,235));
    if (weather) {
        const auto date = weather->calendar();
        s.text(140,68,std::format("{:02}/{:02}/{:04}   /   {}",date.day,date.month,date.year,caption),20,F::amber,F::Face::Mono);
    } else {
        s.text(140,68,std::format("DIA {:02}   /   {}",1+int(now/86400),caption),20,F::amber,F::Face::Mono);
    }
    s.text(140,102,std::format("{:02}:{:02}",t.hour,t.minute),70);
    s.rule(140,193,1320);
    if (s.command("##watch",140,225,560,54,watching() ? "Encerrar vigília" : "Vigiar",true,watching()))
        key(SDL_SCANCODE_X);
    if (s.command("##pace",140,290,560,50,std::format("Velocidade   ×{:g}    /    V",story().times()),watching()))
        key(SDL_SCANCODE_V);
    s.text(140,385,"Despertador",34);
    s.text(140,438,std::format("{:02}:{:02}",alarmMinute_/60,alarmMinute_%60),40);
    constexpr int steps[]{-60,-1,1,60};
    constexpr const char* labels[]{"−1 h","−1 min","+1 min","+1 h"};
    for (int i=0;i<4;++i)
        if (s.command(labels[i],140+i*142.f,496,134,48,labels[i]))
            alarmMinute_ = (alarmMinute_+steps[i]+1440)%1440;
    if (s.command("##set",140,554,560,50,"Marcar próximo horário")) {
        alarmAt_ = std::floor(now/86400)*86400 + alarmMinute_*60;
        if (alarmAt_ <= now) alarmAt_ += 86400;
    }
    if (s.command("##cancel",140,610,560,50,"Cancelar despertador",alarmAt_>0)) alarmAt_=0;
    if (alarmAt_) {
        const auto at = clockAt(alarmAt_);
        s.text(140,682,std::format("Dia {:02}   /   {:02}:{:02}",1+int(alarmAt_/86400),at.hour,at.minute),23,F::amber);
    }
    const bool watchActive = watching();
    if (watchActive) {
        s.text(835,225,"Vigiar até",32);
        if (const auto until = story().until()) {
            const auto end = clockAt(*until);
            s.text(835,278,std::format("{:02}:{:02}",end.hour,end.minute),48);
        }
        if (s.command("##early",835,358,276,54,"−1 hora")) key(SDL_SCANCODE_LEFTBRACKET);
        if (s.command("##late",1120,358,276,54,"+1 hora")) key(SDL_SCANCODE_RIGHTBRACKET);
        s.text(835,450,"O despertador também interrompe a vigília.",23,F::muted);
    } else if (!weather) {
        const auto& v = *ImGui::GetMainViewport();
        const float k = std::min(v.Size.x/1600,v.Size.y/900);
        const ImVec2 c{v.Pos.x+v.Size.x*.5f+356*k,v.Pos.y+v.Size.y*.5f};
        auto& d = *ImGui::GetWindowDrawList();
        if (art::devices) d.AddImage(art::devices,{c.x-236*k,c.y-236*k},{c.x+236*k,c.y+236*k},
                                     {20.f/1792,20.f/832},{492.f/1792,492.f/832});
        else d.AddCircle(c,190*k,F::muted);
        const auto hand = [&](double degrees,float length,float width,ImU32 color) {
            const float angle = float(degrees+9)*.017453293f;
            d.AddLine(c,{c.x+std::sin(angle)*length*k,c.y-std::cos(angle)*length*k},color,width*k);
        };
        const double tod = std::fmod(now,86400.);
        hand(tod/120,99,10,F::ivory);
        hand(tod/10,143,6,F::ivory);
        hand(std::fmod(tod,60.)*6,170,2,F::amber);
        d.AddCircleFilled(c,7*k,F::amber);
    }
    if (weather) {
        constexpr float horizonX = 835, confidenceX = 1270;
        const float top = watchActive ? 500 : 225;
        s.text(horizonX,top,"Previsão · tendências",28);
        s.text(horizonX,top+40,"Mudanças locais podem fugir da previsão.",19,F::muted);
        s.text(confidenceX,top+40,"Confiança",19,F::amber,F::Face::Mono);
        float y = top+74;
        for (const auto& entry : weather->forecast()) {
            s.text(horizonX,y,std::format("+{:02} h",entry.hoursAhead),22,F::amber,F::Face::Mono);
            s.text(985,y,ui::weatherTendency(entry.tendency),24);
            s.text(confidenceX,y,ui::weatherConfidence(entry.confidence),24);
            y += 49;
        }
    }
    if (s.command("##back",96,808,220,46,"Esc   Voltar")) clockOpen_=false;
}

float Case::draw(glm::vec2 reticle, const Settings& settings) {
    const float subtitleScale = settings.subtitleScale / 100.f;
    CameraSurveillance::Export exported;
    while (cameras().takeExport(exported)) {
        const Sample candidate{0, exported.origin, exported.target,
                               exported.elapsed, exported.actor};
        const bool duplicate = std::ranges::any_of(album_, [&](const Sample& other) {
            return candidate.elapsed == other.elapsed && candidate.origin == other.origin &&
                   candidate.actor == other.actor;
        });
        const bool ok = !duplicate && album_.size() < maximumSamples;
        if (ok) album_.push_back(candidate);
        cameras().exportResult(ok);
    }
    const auto* viewport = ImGui::GetMainViewport();
    if (talking() || operating() || items().bagOpen() || photoMode() || !page().empty())
        return viewport->WorkPos.y + viewport->WorkSize.y;

    if (clockOpen_) {
        drawClock(startSeconds+seconds());
        return viewport->WorkPos.y+viewport->WorkSize.y;
    }
    const auto time = clockAt(startSeconds + double(state.elapsed) * clockScale);
    if (settings.showTutorial) tutorial_.draw(*ImGui::GetForegroundDrawList(), viewport->Pos, viewport->Size);

    auto& list = *ImGui::GetForegroundDrawList();
    const ImVec2 top = viewport->Pos;
    const ImVec2 size = viewport->Size;
    const float k = theme::gameScale(size), gutter = 56.f*k;
    const bool gun = items().wielded() == "espingarda", aimed = gun && items().braced();
    const bool reloading = items().reloading().left > 0.f;
    const bool hints = settings.showPrompts && state.difficulty != Difficulty::Extreme && !aimed && !reloading;
    if (hints || gun) {
        const ImU32 shade = IM_COL32(6,12,17,222);
        list.AddRectFilledMultiColor({top.x,top.y+size.y-224*k},{top.x+size.x,top.y+size.y},0,0,shade,shade);
    }
    if (hints) {
        FieldSheet hud(list);
        const auto hint = [&](float x,float y,const char* text) {
            hud.text(x,y,padKeys(text),19,FieldSheet::ivory,FieldSheet::Face::Mono);
        };
        if (seated()) {
            hint(96,777,watching() ? "X  Encerrar vigília" : "X  Vigiar");
            hint(584,777,"U  Relógio");
            if (watching()) {
                hint(828,777,"V  Velocidade");
                hint(1110,777,"[ / ]  Horário");
            }
            hint(96,825,"E  Desembarcar");
        } else {
            hint(96,812,"N  Caderno");
            hint(306,812,"M  Vigilância");
            hint(570,812,"U  Relógio");
            hint(1372,812,"Esc  Pausa");
        }
    }
    const float bottomEdge = top.y + size.y - (hints ? (seated() ? 115.f : 85.f) : 42.f)*k;
    auto* mono = theme::mono ? theme::mono : ImGui::GetFont();
    auto* serif = theme::serif ? theme::serif : ImGui::GetFont();
    const auto info = [&](const char* text, float y) {
        theme::fieldText(list,mono,14.f*k,{top.x+gutter,y},theme::ivoryInk,text);
    };
    if (const auto until = story().until()) {
        const auto end = clockAt(*until);
        char status[95];
        std::snprintf(status,sizeof status,"%02d:%02d   ·   Vigília ×%g até %02d:%02d",
                      time.hour,time.minute,story().times(),end.hour,end.minute);
        info(status,top.y+46.f*k);
    } else if (seated() && !hints) {
        char status[32];
        std::snprintf(status,sizeof status,"%02d:%02d   ·   Cabine",time.hour,time.minute);
        info(status,top.y+46.f*k);
    }

    if (!seated() && !finished() && aimed) {
        const ImVec2 at{top.x+size.x*reticle.x,top.y+size.y*reticle.y};
        list.AddCircleFilled(at,3.f*k,theme::graphite);
        list.AddCircleFilled(at,1.5f*k,theme::ivoryInk);
        if (settings.showPrompts)
            info(items().holdingBreath ? "Respiração presa" : "Shift  Segurar a respiração",bottomEdge-40.f*k);
    }

    if (gun && (aimed || reloading)) {
        char count[16], rest[28];
        std::snprintf(count,sizeof count,"%02d",loaded());
        std::snprintf(rest,sizeof rest,"/ %02d",reserve());
        const float edge = top.x+size.x-gutter, y = bottomEdge-28.f*k;
        const float restWidth = theme::measure(mono,16.f*k,rest).x;
        const float countWidth = theme::measure(serif,37.f*k,count).x;
        theme::fieldText(list,serif,37.f*k,{edge-restWidth-countWidth-10.f*k,y-9.f*k},theme::ivoryInk,count);
        theme::fieldText(list,mono,16.f*k,{edge-restWidth,y+6.f*k},theme::amberInk,rest);
        if (reloading) {
            constexpr std::string_view label = "Recarregando";
            theme::fieldText(list,mono,14.f*k,{edge-theme::measure(mono,14.f*k,label).x,y-26.f*k},theme::ivoryInk,label);
        }
    }

    const float stamina = std::clamp(clinic().stamina(),0.f,1.f);
    const float effortFade = std::clamp((1.f-stamina)*14.f,0.f,1.f);
    if (!seated() && effortFade > 0.f) {
        const float x = top.x+gutter, y = bottomEdge-4.f*k, span = 155.f*k;
        list.AddRectFilled({x,y},{x+span,y+3.f*k},IM_COL32(231,223,201,int(effortFade*100.f)));
        list.AddRectFilled({x,y},{x+span*stamina,y+3.f*k},IM_COL32(243,189,121,int(effortFade*255.f)));
    }
    const float captionWidth = std::min(580.f*k,size.x*.75f), middle = top.x+size.x*.5f;
    float bottom = bottomEdge;
    if (const std::string said = caption(); !said.empty())
        bottom = theme::fieldLine(list,middle,bottom,captionWidth,said,k,false,theme::ivoryInk,subtitleScale);
    if (const int casualty = aid() ? slotOf(aid()->who) : -1; person(casualty)) {
        char care[110];
        std::snprintf(care,sizeof care,"Socorrendo %s · %s",state.members[size_t(casualty)].name,
                      padHint("solte [E] para interromper"));
        bottom = theme::fieldLine(list,middle,bottom,captionWidth,care,k,false,theme::amberInk);
    }
    const char* action = seated() && hints ? nullptr : padHint(prompt_.c_str());
    if (finished() && alarm().empty() && (seated() || prompt_.empty()))
        action = seated() ? padKeys("E Desembarcar · F6 Relatório")
                        : padHint("Ocorrência encerrada · F6 para consultar o relatório");
    else if (prompt_.empty() && seated() && !hints) action = padKeys("E Desembarcar · X Vigiar");
    if (settings.showPrompts && action && *action) bottom = theme::fieldLine(list,middle,bottom,captionWidth,action,k,true);
    if (settings.showNotices && feedbackHold_ > 0.f && !feedback_.empty())
        bottom = theme::fieldLine(list,middle,bottom,captionWidth,padHint(feedback_.c_str()),k,false,theme::amberInk,subtitleScale);
    return bottom;
}

std::string Case::bagTitle() const { return "Inventário da " + spec_.upperId(); }

BagSheet::Row Case::bagRow(std::string_view item, int held) const {
    if (item == "espingarda") return who_.can(Gear::Shotgun) ? Row::Apart : Row::Hidden;
    if (item == "martelo") return who_.can(Gear::Hammer) ? Row::Apart : Row::Hidden;
    if (item == "armadilha" || item == "municao" || item == "bandagem" || item == "antisseptico") return Row::Hidden; // A folha os conta mais abaixo e no canto da tela.
    return held > 0 || gearNamed(item) ? Row::Counted : Row::Hidden;
}

std::vector<Dossier::Line> Case::bagLines() const {
    using enum Line::Kind;
    std::string unused;
    for (const ItemDef& one : room_.items) if (!toolHasFunction(one.id)) {
        if (!unused.empty()) unused += ", ";
        unused += one.name;
    }
    return {
        {Quiet, "Ainda não funciona nesta versão: " + unused + "."},
        {Section, "Preparo"},
        {Text, std::format("Curativos: {}   ·   Antisséptico: {}   ·   Torniquete: {}", clinic().bandages(), clinic().antiseptic(), clinic().tourniquets())},
        {Quiet, padHint("I abre a clínica de campo para diagnóstico e procedimentos.", "{LB}, Clínica: diagnóstico e procedimentos em campo.")},
        {Section, "Dispositivos"},
        {Text, std::format("Armadilha em estoque: {}", items().count("armadilha", Items::hand))},
        {Quiet, padHint("Y na parede arma a armadilha.", "{LB}, Vedar / armadilha: na parede, arma a armadilha.")},
    };
}
} // namespace venn
