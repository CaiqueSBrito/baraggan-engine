"""Monta o pacote Windows x64 a partir de uma build MinGW existente."""

import argparse
import hashlib
import json
from http.client import HTTPException
import os
from pathlib import Path
import re
import shutil
import sys
import tempfile
from urllib.request import urlopen
from zipfile import BadZipFile, ZIP_DEFLATED, ZipFile


ENGINE = Path(__file__).resolve().parents[1]
BUILD_FILES = (
    "vigilia-engine.exe", "umbra-menu.exe", "daylight.dll", "SDL3.dll", "embree4.dll",
    "tbb12.dll", "tbbmalloc.dll", "libgcc_s_seh-1.dll", "libstdc++-6.dll", "libgomp-1.dll",
    "libwinpthread-1.dll", "baraggan-game.exe",
)
# O preparo usa blocks.cpp na chave de cache; a autoria lê as mesmas tabelas do motor.
ENGINE_FILES = (
    "README.md", "GUIA.md", "PADRAO.md", "LICENSE", "TERCEIROS.md", "CMakeLists.txt",
    "scene/blocks.cpp", "src/gameplay/case_actions.hpp",
    *(path.relative_to(ENGINE) for path in sorted((ENGINE / "src").rglob("*.inc"))),
)
ENGINE_TREES = ("assets", "templates", "blueprints", "licencas", "docs", "tests/scenarios")
EXCLUDED_DIRS = {".git", ".umbra", ".mypy_cache", ".pytest_cache", ".ruff_cache", "__pycache__", "projeto", "sdk"}
EXCLUDED_SUFFIXES = {".a", ".appimage", ".o", ".pyc", ".pyo", ".so"}

PYTHON = (
    "https://www.python.org/ftp/python/3.13.17/python-3.13.17-embed-amd64.zip",
    "9e35319bffedab8b36ad44d8f377cb4f1733bcec257a0b6d04d94f01486ddb38",
)
NUMPY = (
    "https://files.pythonhosted.org/packages/45/74/bb9161943fb65caf24e4bb04c788f5c7815e6cb78ac595e7f46781033c82/"
    "numpy-2.5.5-cp313-cp313-win_amd64.whl",
    "e0608d1585557b68dcb6a70a41654f7536567960afad79d91752d2863b242b68",
)
PILLOW = (
    "https://files.pythonhosted.org/packages/d7/ed/1b16fb66a37e1b9e41370b93b2c614c7da761a5b2a41dc333f7af4639962/"
    "pillow-13.0.0-cp313-cp313-win_amd64.whl",
    "9dda0788a9932776a75d8bcc020076edc308ce2508b51f6739a45e3158b3fc42",
)
SOUNDFILE = (
    "https://files.pythonhosted.org/packages/ed/97/b39c18ac1df45e755ca22b8b00e872929da5d107998a207a5e4ac831bfda/"
    "soundfile-0.14.0-py2.py3-none-win_amd64.whl",
    "299491d3499460fb1b74bb4bd78b57ffc2d243a5fafa7b6ec1b264875c78453e",
)
PYTHON_PATHS = ("python313.zip", ".", r"Lib\site-packages", r"..\..\engine\scene", "import site")

# Referências oficiais para os avisos, não versões deduzidas dos DLLs da build.
LOCAL_DLL_LICENSES = (
    ("Embree", "embree4.dll", "RenderKit/embree", "v4.5.0",
     ("LICENSE.txt", "third-party-programs.txt")),
    ("oneTBB", "tbb12.dll e tbbmalloc.dll", "uxlfoundation/oneTBB", "v2022.0.0",
     ("LICENSE.txt", "third-party-programs.txt")),
    ("GCC", "libgcc_s_seh-1.dll, libstdc++-6.dll e libgomp-1.dll", "gcc-mirror/gcc", "releases/gcc-13.2.0",
     ("COPYING3", "COPYING.RUNTIME")),
    ("MinGW-w64", "libwinpthread-1.dll e runtime MinGW-w64", "mingw-w64/mingw-w64", "v13.0.0",
     ("COPYING.MinGW-w64-runtime/COPYING.MinGW-w64-runtime.txt", "mingw-w64-libraries/winpthreads/COPYING")),
)

WINDOWS_README = """# Baraggan — Windows x64

Extraia o ZIP inteiro. É necessário um driver de vídeo com suporte a Vulkan 1.3.
Instale o [Visual C++ Redistributable x64](https://aka.ms/vs/17/release/vc_redist.x64.exe) para o cálculo de luz com Embree.
O Python já vem no pacote; não é preciso instalá-lo.

- `Baraggan.cmd`: sem argumentos, abre a tela de projetos. Também aceita subcomandos e opções.
- `engine\\run.cmd`: executa a engine ou um subcomando, sem acrescentar argumentos.

Consulte o [Guia da engine](engine/GUIA.md) e os [avisos do runtime](runtime/licencas/ORIGENS.md).
"""


class PackageError(Exception):
    pass


def package_name():
    cmake = ENGINE / "CMakeLists.txt"
    version = re.search(
        r"^[ \t]*project\s*\(\s*Baraggan\s+VERSION\s+([0-9]+(?:\.[0-9]+){0,3})(?=\s|\))",
        cmake.read_text(encoding="utf-8"), re.MULTILINE | re.IGNORECASE,
    )
    if not version:
        raise PackageError(f"Versão de project(Baraggan VERSION …) não encontrada em {cmake}.")
    return f"Baraggan-{version[1]}-pre-alpha-windows-x86_64"


def validate_inputs(build):
    for path in (
        *(build / name for name in BUILD_FILES),
        *(ENGINE / name for name in ENGINE_FILES),
        ENGINE / "scene/launch.py", ENGINE / "scene/tutorials.json",
    ):
        if not path.is_file():
            raise PackageError(f"Arquivo obrigatório ausente: {path}")
    for path in (build / "livre", *(ENGINE / name for name in ENGINE_TREES)):
        if not path.is_dir():
            raise PackageError(f"Pasta obrigatória ausente: {path}")
    shaders = sorted(path for path in build.glob("*.spv") if path.is_file())
    if not shaders:
        raise PackageError(f"Nenhum shader *.spv encontrado em {build}.")
    return shaders


def raise_walk_error(error):
    raise error


def windows_manual(path):
    # O editor e a CLI leem o mesmo catálogo. Os exemplos do ZIP usam cmd.exe.
    def adapt(text):
        text = text.replace("./engine/run", "Baraggan.cmd").replace("$HOME", "%USERPROFILE%")
        return re.sub(r"\$([A-Z_]+)", r"%\1%", text)

    catalog = json.loads(path.read_text(encoding="utf-8"))
    for entry in catalog:
        if entry["id"] == "terminal-bancada-isolada":
            continue  # A bancada virtual só existe no Linux.
        entry["steps"] = [adapt(s) for s in entry["steps"]]
        entry["commands"] = [adapt(c).replace("'", '"') for c in entry["commands"]]
    return json.dumps(catalog, ensure_ascii=False)


def add_tree(package, source, destination, work, *, scene=False):
    for current, dirs, files in os.walk(source, onerror=raise_walk_error):
        current = Path(current)
        dirs[:] = sorted(name for name in dirs if name.lower() not in EXCLUDED_DIRS and current / name != work)
        prefix = destination / current.relative_to(source)
        if not scene:
            package.write(current, prefix.as_posix())
        for name in sorted(files):
            path = current / name
            if scene:
                if path == source / "tutorials.json":
                    package.writestr((prefix / name).as_posix(), windows_manual(path))
                    continue
                if path.suffix not in {".py", ".json", ".glb"} or (
                        name.startswith("test_") and path.suffix == ".py"):
                    continue
            elif path.suffix.lower() in EXCLUDED_SUFFIXES or ".so." in name.lower():
                continue
            package.write(path, (prefix / name).as_posix())


def download_verified(url, expected, target):
    digest = hashlib.sha256()
    try:
        with urlopen(url, timeout=60) as response, target.open("wb") as output:
            while chunk := response.read(1024 * 1024):
                digest.update(chunk)
                output.write(chunk)
    except (OSError, HTTPException) as error:
        raise PackageError(f"Falha ao baixar {url}: {error}") from error
    actual = digest.hexdigest()
    if actual != expected:
        raise PackageError(f"SHA-256 incorreto em {url}: esperado {expected}, recebido {actual}.")


def copy_member(source, name, package, destination):
    with source.open(name) as input_file, package.open(destination, "w") as output:
        shutil.copyfileobj(input_file, output)


def add_runtime(package, root, work):
    python = f"{root}/runtime/python"
    site_packages = f"{python}/Lib/site-packages"
    download = work / "download.zip"
    for (url, digest), destination in ((PYTHON, python), (NUMPY, site_packages), (PILLOW, site_packages)):
        download_verified(url, digest, download)
        with ZipFile(download) as source:
            for member in source.infolist():
                if member.is_dir():
                    continue
                if destination == python and member.filename == "python313._pth":
                    continue
                copy_member(source, member, package, f"{destination}/{member.filename}")
    package.writestr(f"{python}/python313._pth", "\n".join(PYTHON_PATHS) + "\n")

    download_verified(*SOUNDFILE, download)
    with ZipFile(download) as source:
        copy_member(source, "_soundfile_data/libsndfile_x64.dll", package, f"{root}/engine/build/sndfile.dll")
        license_prefix = "soundfile-0.14.0.dist-info/"
        licenses = [name for name in source.namelist() if name.startswith(license_prefix)
                    and not name.endswith("/") and name[len(license_prefix):].startswith(("LICENSE", "licenses/"))]
        if not licenses:
            raise PackageError("Licença ausente no wheel do SoundFile.")
        for name in ("_soundfile_data/COPYING", "licensing/license_notes.md", *licenses):
            copy_member(source, name, package, f"{root}/runtime/licencas/SoundFile/{name}")


def add_license_notices(package, root):
    destination = f"{root}/runtime/licencas"
    lines = [
        "# Origens e licenças do runtime Windows x64", "", "## Artefatos baixados", "",
    ]
    for label, (url, digest) in (("CPython", PYTHON), ("NumPy", NUMPY), ("Pillow", PILLOW), ("SoundFile", SOUNDFILE)):
        lines.append(f"- [{label}]({url}) — SHA-256 `{digest}`.")
    lines += [
        "",
        "As licenças do CPython, NumPy e Pillow permanecem nos diretórios originais do runtime Python.",
        "`engine/build/sndfile.dll` vem de `_soundfile_data/libsndfile_x64.dll` no wheel do SoundFile.",
        "O wrapper não é instalado. O [código do SoundFile 0.14.0](https://github.com/bastibe/python-soundfile/tree/0.14.0)",
        "aponta para o [submódulo com o binário e a receita de build Windows]"
        "(https://github.com/bastibe/libsndfile-binaries/tree/a3e6f9769d0c7e91d2d036cf0fdbe5b4bbf18b87).",
        "O código do [libsndfile](https://github.com/libsndfile/libsndfile) e as referências para FLAC, Ogg,",
        "Vorbis, Opus, mpg123 e LAME complementam os textos do wheel: veja as",
        "[notas e referências dos codecs](SoundFile/licensing/license_notes.md) e [COPYING](SoundFile/_soundfile_data/COPYING).",
        "", "## DLLs fornecidos na build MinGW", "",
        "As revisões abaixo são as fontes dos avisos incluídos e não identificam os DLLs locais.",
        "Antes de publicar, confronte os arquivos de `--build` com as versões, fontes, eventuais patches",
        "e avisos efetivamente usados, inclusive os da toolchain. Confirme também o código-fonte",
        "correspondente ao libsndfile e aos codecs e as condições de redistribuição aplicáveis.",
        "",
        "- SDL3.dll: aviso em `engine/licencas/SDL.txt`; [código-fonte](https://github.com/libsdl-org/SDL).",
    ]
    for label, files, repo, ref, notices in LOCAL_DLL_LICENSES:
        tree_url = f"https://github.com/{repo}/tree/{ref}"
        lines.append(f"- {files}: [{label}, fontes e avisos]({tree_url}).")
        for name in notices:
            url = f"https://raw.githubusercontent.com/{repo}/{ref}/{name}"
            try:
                with urlopen(url, timeout=60) as response:
                    package.writestr(f"{destination}/{label}/{name}", response.read())
            except (OSError, HTTPException) as error:
                raise PackageError(f"Falha ao incluir o aviso oficial {url}: {error}") from error
    package.writestr(f"{destination}/ORIGENS.md", "\n".join(lines) + "\n")


def add_entry_points(package, root):
    top = r'"%~dp0runtime\python\python.exe" -X utf8 "%~dp0engine\scene\launch.py"'
    engine = r'"%~dp0..\runtime\python\python.exe" -X utf8 "%~dp0scene\launch.py"'
    header = ("@echo off", "setlocal DisableDelayedExpansion", 'set "ERRORLEVEL="')
    exit_code = "exit /b %errorlevel%"
    scripts = (
        ("Baraggan.cmd", (*header, "if [%1]==[] goto projects", f"{top} %*", exit_code,
                         ":projects", f"{top} projects", exit_code)),
        ("engine/run.cmd", (*header, f"{engine} %*", exit_code)),
    )
    for name, lines in scripts:
        package.writestr(f"{root}/{name}", "\r\n".join((*lines, "")))


def build_package(build, output):
    root = package_name()
    destination = output / f"{root}.zip"
    if os.path.lexists(destination):
        raise PackageError(f"O caminho de saída já existe: {destination}")
    shaders = validate_inputs(build)
    output.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".baraggan-", dir=output) as temp:
        work = Path(temp)
        pending = work / "pacote.zip"
        packaged_engine = Path(root) / "engine"
        packaged_build = packaged_engine / "build"
        with ZipFile(pending, "w", ZIP_DEFLATED, strict_timestamps=False) as package:
            for path in (*(build / name for name in BUILD_FILES), *shaders):
                package.write(path, (packaged_build / path.name).as_posix())
            add_tree(package, build / "livre", packaged_build / "livre", work)
            for name in ENGINE_FILES:
                package.write(ENGINE / name, (packaged_engine / name).as_posix())
            for name in ENGINE_TREES:
                add_tree(package, ENGINE / name, packaged_engine / name, work)
            add_tree(package, ENGINE / "scene", packaged_engine / "scene", work, scene=True)
            add_runtime(package, root, work)
            add_license_notices(package, root)
            add_entry_points(package, root)
            package.writestr(f"{root}/LEIA-ME-WINDOWS.md", WINDOWS_README)
        # O link no mesmo sistema de arquivos publica o ZIP fechado sem substituir outro processo.
        try:
            os.link(pending, destination)
        except FileExistsError as error:
            raise PackageError(f"O caminho de saída já existe: {destination}") from error
    return destination


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", required=True, type=Path, metavar="DIR", help="pasta da build MinGW x64")
    parser.add_argument("--output", required=True, type=Path, metavar="DIR", help="pasta de saída do ZIP")
    args = parser.parse_args()
    try:
        destination = build_package(args.build.resolve(), args.output.resolve())
    except (PackageError, OSError, BadZipFile, KeyError, ValueError) as error:
        print(f"Erro ao montar o pacote Windows: {error}", file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        print("Montagem do pacote Windows interrompida.", file=sys.stderr)
        return 130
    print(destination)
    return 0


if __name__ == "__main__":
    sys.exit(main())
