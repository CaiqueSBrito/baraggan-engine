"""Testes de carregamento, persistência e validação de preferências (settings.cpp)."""
import os
from pathlib import Path
import shlex
import shutil
import subprocess
from tempfile import TemporaryDirectory
import unittest

SCENE = Path(__file__).resolve().parent
ENGINE = SCENE.parent
BUILD = ENGINE / 'build'

PROBE_CPP = r'''
#include "venn/settings.hpp"
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

#define CHECK(expr) do { if (!(expr)) { std::cerr << "FAIL linha " << __LINE__ << ": " #expr "\n"; return 1; } } while (0)

namespace fs = std::filesystem;

static bool approx(float a, float b) { return std::fabs(a - b) < 1e-4f; }

static void writeText(const fs::path& p, const std::string& content) {
    fs::create_directories(p.parent_path());
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out << content;
}

int main(int argc, char** argv) {
    CHECK(argc == 2);
    const fs::path root = argv[1];

    // 1. Pasta inexistente -> padrões.
    {
        const auto s = venn::loadSettings(root / "ausente");
        CHECK(!s.fullscreen && s.vsync && s.fpsLimit == 0);
        CHECK(s.dlss == venn::Upscale::Off && !s.rays && approx(s.brightness, 1.0f));
        CHECK(s.masterVolume == 100 && s.voiceVolume == 100 && s.effectsVolume == 100 && s.ambientVolume == 100);
        CHECK(approx(s.mouseSensitivity, 1.0f) && approx(s.padSensitivity, 1.0f));
        CHECK(!s.invertY && s.vibration && s.subtitleScale == 100);
    }

    // 2. Round-trip completo + troca atômica sem temporários sobrando.
    {
        const fs::path dir = root / "roundtrip";
        venn::Settings s{};
        s.fullscreen = true;
        s.vsync = false;
        s.fpsLimit = 144;
        s.dlss = venn::Upscale::Quality;
        s.rays = true;
        s.brightness = 1.75f;
        s.masterVolume = 70;
        s.voiceVolume = 55;
        s.effectsVolume = 40;
        s.ambientVolume = 25;
        s.mouseSensitivity = 1.4f;
        s.padSensitivity = 0.8f;
        s.invertY = true;
        s.vibration = false;
        s.subtitleScale = 150;
        CHECK(venn::saveSettings(dir, s));

        int count = 0;
        for (const auto& entry : fs::directory_iterator(dir)) {
            CHECK(entry.path().filename() == "opcoes.json");
            ++count;
        }
        CHECK(count == 1);

        const auto loaded = venn::loadSettings(dir);
        CHECK(loaded.fullscreen == true && loaded.vsync == false && loaded.fpsLimit == 144);
        CHECK(loaded.dlss == venn::Upscale::Quality && loaded.rays == true && approx(loaded.brightness, 1.75f));
        CHECK(loaded.masterVolume == 70 && loaded.voiceVolume == 55 && loaded.effectsVolume == 40 && loaded.ambientVolume == 25);
        CHECK(approx(loaded.mouseSensitivity, 1.4f) && approx(loaded.padSensitivity, 0.8f));
        CHECK(loaded.invertY == true && loaded.vibration == false && loaded.subtitleScale == 150);
    }

    // 3. Arquivo inválido / formato != 1 / raiz errada -> todos padrões.
    {
        const fs::path d1 = root / "corrupt";
        writeText(d1 / "opcoes.json", "{json quebrado");
        const auto s1 = venn::loadSettings(d1);
        CHECK(s1.masterVolume == 100 && s1.subtitleScale == 100 && s1.vsync);

        const fs::path d2 = root / "array_root";
        writeText(d2 / "opcoes.json", "[1,2,3]");
        const auto s2 = venn::loadSettings(d2);
        CHECK(s2.masterVolume == 100 && s2.fpsLimit == 0);

        const fs::path d3 = root / "bad_format";
        writeText(d3 / "opcoes.json", R"({"formato": 99, "som": {"geral": 10}})");
        const auto s3 = venn::loadSettings(d3);
        CHECK(s3.masterVolume == 100);
    }

    // 4. Campos individuais inválidos caem no padrão só naquele campo.
    {
        const fs::path dir = root / "partial";
        writeText(dir / "opcoes.json", R"({
            "formato": 1,
            "video": { "tela_cheia": true, "vsync": false, "limite_fps": 5, "dlss": "invalido", "raios": true, "brilho": 0.01 },
            "som": { "geral": 150, "vozes": -1, "efeitos": 42, "ambiente": 63 },
            "controles": { "sensibilidade_mouse": "alta", "sensibilidade_controle": 2.2, "inverter_vertical": true, "vibracao": false },
            "conforto": { "tamanho_legenda": 110 }
        })");
        const auto s = venn::loadSettings(dir);
        CHECK(s.fullscreen == true);
        CHECK(s.vsync == false);
        CHECK(s.fpsLimit == 0);
        CHECK(s.dlss == venn::Upscale::Off);
        CHECK(s.rays == true);
        CHECK(approx(s.brightness, 1.0f));
        CHECK(s.masterVolume == 100);
        CHECK(s.voiceVolume == 100);
        CHECK(s.effectsVolume == 42);
        CHECK(s.ambientVolume == 63);
        CHECK(approx(s.mouseSensitivity, 1.0f));
        CHECK(approx(s.padSensitivity, 2.2f));
        CHECK(s.invertY == true);
        CHECK(s.vibration == false);
        CHECK(s.subtitleScale == 100);
    }

    // 5. Limite FPS > 1000 cai no padrão.
    {
        const fs::path dir = root / "fps_high";
        writeText(dir / "opcoes.json", R"({"formato": 1, "video": {"limite_fps": 9999}})");
        CHECK(venn::loadSettings(dir).fpsLimit == 0);
    }

    // 6. Resets isolados por aba.
    {
        venn::Settings s{};
        s.fullscreen = true; s.fpsLimit = 120; s.masterVolume = 10; s.invertY = true; s.subtitleScale = 125;
        venn::resetVideo(s);
        CHECK(!s.fullscreen && s.fpsLimit == 0 && s.masterVolume == 10 && s.invertY && s.subtitleScale == 125);
        venn::resetAudio(s);
        CHECK(s.masterVolume == 100 && s.invertY && s.subtitleScale == 125);
        venn::resetControls(s);
        CHECK(!s.invertY && s.subtitleScale == 125);
        venn::resetComfort(s);
        CHECK(s.subtitleScale == 100);
    }

    // 7. applyOverrides não altera o salvo.
    {
        venn::Settings saved{};
        saved.dlss = venn::Upscale::Off;
        saved.rays = false;
        venn::SettingsOverrides ov{};
        ov.dlss = true;
        ov.dlssValue = venn::Upscale::Performance;
        ov.rays = true;
        ov.raysValue = true;
        const auto active = venn::applyOverrides(saved, ov);
        CHECK(saved.dlss == venn::Upscale::Off && !saved.rays);
        CHECK(active.dlss == venn::Upscale::Performance && active.rays);
    }

    // 8. frameIntervalNs.
    CHECK(venn::frameIntervalNs(0) == 0);
    CHECK(venn::frameIntervalNs(60) == (1000000000ULL + 59ULL) / 60ULL);
    CHECK(venn::frameIntervalNs(100) == 10000000ULL);
    std::cout << "OK\n";
    return 0;
}
'''


def _find_settings_target(env):
    found = subprocess.run(['ninja', '-t', 'targets', 'all'], cwd=BUILD, env=env, capture_output=True, text=True)
    if found.returncode != 0:
        return None
    for line in found.stdout.splitlines():
        target = line.split(':', 1)[0].strip()
        if target.endswith('venn/settings.cpp.o'):
            return target
    return None


def _compile_probe(folder):
    env = os.environ.copy()
    if not (BUILD / 'build.ninja').exists() or not shutil.which('ninja', path=env.get('PATH')):
        raise unittest.SkipTest('pasta de build ou ninja ausente')
    target = _find_settings_target(env)
    if not target:
        raise unittest.SkipTest('alvo settings.cpp.o não encontrado no build')
    found = subprocess.run(['ninja', '-t', 'commands', target], cwd=BUILD, env=env, capture_output=True, text=True)
    if found.returncode != 0 or not found.stdout.strip():
        raise unittest.SkipTest('ninja não retornou comando para settings.cpp.o')
    command = shlex.split(found.stdout.splitlines()[-1])
    for flag, extra in (('-MT', 1), ('-MF', 1), ('-o', 1), ('-c', 1), ('-MD', 0), ('-O3', 0)):
        if flag in command:
            at = command.index(flag)
            del command[at:at + 1 + extra]

    probe_src = folder / 'settings_probe.cpp'
    probe_src.write_text(PROBE_CPP, encoding='utf-8')
    settings_obj = folder / 'settings.o'
    probe_obj = folder / 'settings_probe.o'
    exe = folder / 'settings_probe'
    subprocess.run([*command, '-O1', '-I', str(ENGINE), '-o', str(settings_obj), '-c',
                    str(ENGINE / 'venn' / 'settings.cpp')], cwd=BUILD, env=env, check=True)
    subprocess.run([*command, '-O1', '-I', str(ENGINE), '-o', str(probe_obj), '-c',
                    str(probe_src)], cwd=BUILD, env=env, check=True)
    subprocess.run([command[0], str(settings_obj), str(probe_obj), '-o', str(exe)], env=env, check=True)
    return exe


class SettingsTests(unittest.TestCase):
    def test_settings_behavior(self):
        with TemporaryDirectory() as tmp:
            folder = Path(tmp)
            exe = _compile_probe(folder)
            proc = subprocess.run([str(exe), str(folder / 'data')], capture_output=True, text=True, check=False)
            self.assertEqual(proc.returncode, 0, msg=proc.stderr + proc.stdout)
            self.assertIn('OK', proc.stdout)


if __name__ == '__main__':
    unittest.main()
