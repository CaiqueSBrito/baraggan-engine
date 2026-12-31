#include "../../src/world/weather.hpp"
#include <nlohmann/json.hpp>
#include <cmath>
#include <iostream>
#include <stdexcept>

using namespace venn;
using json = nlohmann::json;

static void require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

int main() {
    try {
        {
            constexpr float rain = 1.f;
            constexpr double tolerance = 1.e-5;
            Weather storm(Weather::defaultSeed);
            StormThunder first{}, second{};
            double previousStart = 0.;
            int count = 0;
            for (double to = .25; to <= 500.; to += .25) {
                const double from = to - .25;
                const auto thunder = storm.evaluate(from, to, rain).thunder;
                if (!thunder.due) continue;
                const double strikeStart = thunder.at - thunder.delay;
                require(from < strikeStart && strikeStart <= to, "clarão anunciado fora da janela");
                require(thunder.delay >= 1.09 - tolerance && thunder.delay <= 6.02 + tolerance,
                        "atraso do trovão fora da faixa física");
                require(thunder.volume > 0.f, "trovão agendado sem volume");
                require(count == 0 || strikeStart - previousStart >= 38.25 - tolerance,
                        "descargas anunciadas próximas demais");
                if (count == 0) first = thunder;
                if (count == 1) second = thunder;
                previousStart = strikeStart;
                ++count;
            }
            require(count >= 4, "menos de quatro descargas em 500 s");

            const double firstStart = first.at - first.delay;
            Weather crossing(Weather::defaultSeed);
            const auto flash = crossing.evaluate(firstStart - .025, firstStart + .025, rain);
            require(flash.lightning > 0.f, "clarão sem brilho após o início");
            require(flash.thunder.due && std::abs(flash.thunder.at - first.at) <= tolerance,
                    "cruzar o primeiro clarão não anunciou o mesmo trovão");
            require(!crossing.evaluate(firstStart, firstStart, rain).thunder.due,
                    "janela vazia reenfileirou o trovão");
            require(!crossing.evaluate(firstStart, firstStart + .1, rain).thunder.due,
                    "borda aberta reenfileirou o trovão");

            Weather jumped(Weather::defaultSeed);
            const double destination = firstStart + 10.;
            require(!jumped.evaluate(destination, destination, rain).thunder.due,
                    "consulta no destino anunciou descarga anterior");
            const double secondStart = second.at - second.delay;
            const auto next = jumped.evaluate(destination, secondStart + .125, rain).thunder;
            require(next.due && std::abs(next.at - second.at) <= tolerance,
                    "janela após o salto não anunciou o segundo trovão");
            std::cout << "agenda de descarga, atraso e recusa de repetição: ok\n";
        }
        {
            constexpr double dryAt = 6. * 3600.;
            constexpr double firstDry = dryAt + 30. * 60.;
            constexpr double laterDry = firstDry + 2. * 3600.;
            Weather drying(93);
            drying.begin(0.);
            drying.setOverride(WeatherOverride::Explicit, WeatherPreset::Storm);
            drying.advanceTo(dryAt);
            drying.setOverride(WeatherOverride::Explicit, WeatherPreset::Dry);
            drying.advanceTo(firstDry);
            const float soil = drying.groundMoisture(), water = drying.surfaceWater();
            require(drying.conditions().precipitation == 0.f, "estiagem não parou a chuva");
            require(soil > 0.f && water > 0.f, "água ou umidade desapareceu com a chuva");
            const auto drySave = drying.save();
            for (int i = 0; i < 4; ++i) {
                drying.advanceTo(firstDry);
                require(drying.save() == drySave, "relógio parado alterou o estado do clima");
            }

            drying.advanceTo(laterDry);
            require(drying.worldTime() == laterDry, "relógio não avançou na estiagem");
            require(drying.groundMoisture() < soil && drying.surfaceWater() < water,
                    "água ou umidade não diminuiu na estiagem");
            Weather restoredDry;
            restoredDry.load(drySave);
            for (double to = firstDry + 60.; to <= laterDry; to += 60.) restoredDry.advanceTo(to);
            require(restoredDry.save() == drying.save(), "secagem após carga divergiu do salto único");
            std::cout << "estiagem, relógio parado e secagem após carga: ok\n";
        }

        constexpr double start = 23. * 3600. + 59. * 60.;
        constexpr double end = start + 48. * 3600.;
        Weather frames(17), batches(17), jump(17);
        frames.begin(start); batches.begin(start); jump.begin(start);
        const auto initial = jump.save();
        jump.advanceTo(start + 60.);
        const auto midnight = jump.save();
        require(midnight["frontStart"] == initial["frontStart"] && midnight["frontEnd"] == initial["frontEnd"] && midnight["rng"] == initial["rng"], "meia-noite remontou frente");
        require(jump.calendar().day != frames.calendar().day && jump.calendar().moonPhase != frames.calendar().moonPhase, "calendário ou lua não avançou");
        for (int i=1; i<=int((end-start)*4); ++i) frames.advanceTo(start + i*.25);
        for (double t=start+777.; t<end; t+=777.) batches.advanceTo(t);
        batches.advanceTo(end); jump.advanceTo(end);
        require(frames.save() == batches.save() && frames.save() == jump.save(), "cadências divergentes");
        std::cout << "cadências, espera e meia-noite: ok\n";

        Weather original(93), restored(1), natural(93);
        original.begin(0); natural.begin(0);
        original.advanceTo(5400); natural.advanceTo(5400);
        original.setOverride(WeatherOverride::Explicit, WeatherPreset::Storm, 18000.);
        original.advanceTo(9000); natural.advanceTo(9000);
        auto saved = original.save();
        restored.load(saved);
        require(restored.save() == saved, "carga diferente");
        for (int i=0; i<10; ++i) (void)restored.forecast();
        require(restored.save() == saved, "previsão alterou estado");
        original.advanceTo(18000); restored.advanceTo(18000); natural.advanceTo(18000);
        require(original.save() == restored.save(), "carga divergiu durante controle");
        require(original.conditions().precipitation > .8f && original.groundMoisture() > .4f && original.surfaceWater() > 0.f, "chuva não acumulou água ou terminou abruptamente");
        const float soil = original.groundMoisture(), water = original.surfaceWater();
        original.advanceTo(18060); restored.advanceTo(18060); natural.advanceTo(18060);
        require(original.conditions().precipitation > .7f && original.groundMoisture() > soil*.9f && original.surfaceWater() > water*.9f, "fim do controle secou instantaneamente");
        original.advanceTo(21600); restored.advanceTo(21600); natural.advanceTo(21600);
        require(original.save() == restored.save(), "carga divergiu após controle");
        require(std::abs(original.conditions().precipitation-natural.conditions().precipitation)<1.e-6f, "não convergiu ao natural");
        std::cout << "carga, previsão, chuva e término: ok\n";

        Weather controls(7);
        controls.begin(0);
        controls.setOverride(WeatherOverride::Rule, WeatherPreset::Rain);
        controls.advanceTo(1800);
        require(controls.conditions().precipitation > .5f && controls.conditions().electrical == 0.f, "chuva sem eletricidade");
        controls.setOverride(WeatherOverride::Explicit, WeatherPreset::Dry);
        controls.advanceTo(3600);
        require(controls.conditions().precipitation == 0.f, "prioridade explícita");
        controls.setOverride(WeatherOverride::Explicit, std::nullopt);
        controls.advanceTo(5400);
        require(controls.conditions().precipitation > .5f, "regra não voltou");
        Weather other(8); other.begin(0); other.advanceTo(5400);
        require(other.save()["rng"] != controls.save()["rng"], "sementes não divergiram");
        auto before = controls.save();
        auto corrupt = before; corrupt["rng"] = 0;
        bool rejected = false;
        try { controls.load(corrupt); } catch (const std::exception&) { rejected = true; }
        require(rejected && controls.save() == before, "carga inválida modificou estado");
        corrupt = before; corrupt["frontEnd"] = corrupt["frontStart"];
        rejected = false;
        try { controls.load(corrupt); } catch (const std::exception&) { rejected = true; }
        require(rejected && controls.save() == before, "frente inválida aceita");
        std::cout << "prioridade, sementes e corrupção: ok\n";

        constexpr double day = 86400.;
        constexpr double dailyStart = 20. * 3600.;
        constexpr double midnightTime = day;
        constexpr double dawn = day + 6. * 3600.;
        constexpr double dailyEnd = dailyStart + 30. * 3600.;
        const WeatherDailyRule nightly{21*3600,6*3600,WeatherPreset::Storm,std::nullopt};
        Weather minutes(41), partial(41), resumed(1), baseline(41), tenDays(41);
        minutes.begin(dailyStart); partial.begin(dailyStart); baseline.begin(dailyStart);
        tenDays.begin(dailyStart);
        minutes.setDailyRule(nightly); partial.setDailyRule(nightly); tenDays.setDailyRule(nightly);
        const auto registered = partial.save();
        partial.setDailyRule(nightly);
        require(partial.save() == registered, "registrar regra igual reiniciou transição");
        for (double t=dailyStart+60.; t<=dailyEnd; t+=60.) minutes.advanceTo(t);
        partial.advanceTo(21.*3600. + 15.*60.);
        const auto duringBlend = partial.save();
        resumed.load(duringBlend);
        require(resumed.save() == duringBlend, "carga alterou transição diária");
        partial.advanceTo(midnightTime-60.); resumed.advanceTo(midnightTime-60.);
        const auto beforeMidnight = resumed.save();
        partial.advanceTo(midnightTime); resumed.advanceTo(midnightTime);
        require(resumed.save()["blendStart"] == beforeMidnight["blendStart"] &&
                resumed.conditions().precipitation > .89f, "meia-noite reiniciou regra diária");
        partial.advanceTo(dawn-60.); resumed.advanceTo(dawn-60.); baseline.advanceTo(dawn-60.);
        const float beforeDawn = resumed.conditions().precipitation;
        partial.advanceTo(dawn); resumed.advanceTo(dawn); baseline.advanceTo(dawn);
        require(std::abs(resumed.conditions().precipitation-beforeDawn) < 1.e-6f &&
                resumed.conditions().precipitation > .8f, "fim diário interrompeu chuva");
        partial.advanceTo(dawn+1800.); resumed.advanceTo(dawn+1800.); baseline.advanceTo(dawn+1800.);
        require(std::abs(resumed.conditions().precipitation-baseline.conditions().precipitation)<1.e-6f,
                "fim diário não convergiu ao clima natural");
        partial.advanceTo(dailyEnd); resumed.advanceTo(dailyEnd);
        require(minutes.save() == partial.save() && minutes.save() == resumed.save(),
                "regra diária divergiu em salto ou carga");
        Weather longMinutes(41); longMinutes.begin(dailyStart); longMinutes.setDailyRule(nightly);
        const double longEnd = dailyStart + 10.*day;
        for (double t=dailyStart+60.; t<=longEnd; t+=60.) longMinutes.advanceTo(t);
        tenDays.advanceTo(longEnd);
        require(longMinutes.save() == tenDays.save(), "dez dias divergiram por cadência");

        Weather priority(41), naturalDaily(41);
        priority.begin(dailyStart); naturalDaily.begin(dailyStart);
        priority.setDailyRule(nightly);
        const double overrideStart = day + 1.*3600.;
        const double overrideEnd = day + 3.*3600.;
        priority.advanceTo(overrideStart); naturalDaily.advanceTo(overrideStart);
        priority.setOverride(WeatherOverride::Explicit, WeatherPreset::Dry, overrideEnd);
        priority.advanceTo(overrideStart+1800.);
        require(priority.conditions().precipitation == 0.f, "controle explícito não secou madrugada");
        priority.advanceTo(overrideEnd);
        require(priority.conditions().precipitation == 0.f, "prazo explícito terminou abruptamente");
        priority.advanceTo(overrideEnd+1800.);
        require(priority.conditions().precipitation > .89f, "tempestade diária não retomou");
        priority.setOverride(WeatherOverride::Rule, WeatherPreset::Rain);
        priority.setOverride(WeatherOverride::Explicit, WeatherPreset::Dry);
        priority.clearRules();
        priority.advanceTo(overrideEnd+3600.);
        require(priority.conditions().precipitation == 0.f, "limpeza removeu controle explícito");
        priority.setOverride(WeatherOverride::Explicit, std::nullopt);
        naturalDaily.advanceTo(overrideEnd+5400.); priority.advanceTo(overrideEnd+5400.);
        require(priority.save()["effective"] == naturalDaily.save()["effective"],
                "limpeza não recuperou frente natural");
        require(!priority.save().contains("daily") && priority.worldTime() == naturalDaily.worldTime(),
                "limpeza alterou relógio ou preservou diária");

        auto invalidDaily = duringBlend;
        invalidDaily["daily"]["startSecond"] = 86400;
        rejected = false;
        try { resumed.load(invalidDaily); } catch (const std::exception&) { rejected = true; }
        require(rejected && resumed.save() == minutes.save(), "carga diária inválida modificou estado");
        invalidDaily = duringBlend;
        invalidDaily["daily"]["inside"] = 3;
        rejected = false;
        try { resumed.load(invalidDaily); } catch (const std::exception&) { rejected = true; }
        require(rejected && resumed.save() == minutes.save(), "preset diário inválido aceito");
        auto legacy = duringBlend; legacy.erase("daily");
        resumed.load(legacy);
        require(!resumed.save().contains("daily"), "carga antiga preservou regra diária");

        Weather variants(41);
        variants.begin(dailyStart);
        variants.setDailyRule(WeatherDailyRule{21*3600,6*3600,WeatherPreset::Storm,WeatherPreset::Dry});
        const auto forecastBefore = variants.save();
        const auto predicted = variants.forecast();
        require(predicted[0].tendency == WeatherRegime::Storm &&
                predicted[2].tendency == WeatherRegime::Clear &&
                variants.save() == forecastBefore, "previsão diária incorreta ou mutável");
        variants.setDailyRule(WeatherDailyRule{0,0,WeatherPreset::Storm,WeatherPreset::Dry});
        variants.advanceTo(dailyStart+1800.);
        require(variants.conditions().precipitation == 0.f, "intervalo vazio não usou exterior");
        const auto validState = variants.save();
        rejected = false;
        try { variants.setDailyRule(WeatherDailyRule{-1,0,WeatherPreset::Rain,std::nullopt}); }
        catch (const std::exception&) { rejected = true; }
        require(rejected && variants.save() == validState, "regra diária inválida modificou estado");
        variants.begin(dailyStart);
        require(!variants.save().contains("daily"), "início preservou regra diária anterior");
        std::cout << "regra diária, saltos, carga e prioridade: ok\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "falha: " << e.what() << '\n';
        return 1;
    }
}
