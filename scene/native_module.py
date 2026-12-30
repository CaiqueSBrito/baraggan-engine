"""Autorização local de código nativo. O projeto não pode autorizar a si próprio."""
import hashlib
import os
import re
from pathlib import Path

from host import ENGINE_EXE
import project

ENGINE_BUILD = Path(__file__).resolve().parents[1] / 'build'
STAMP = ENGINE_BUILD / 'gerado' / 'baraggan_build.hpp'
EXE = ENGINE_BUILD / ENGINE_EXE


def _approval(module):
    config = Path(os.environ.get('XDG_CONFIG_HOME') or Path.home() / '.config')
    key = hashlib.sha256(os.fsencode(module.absolute())).hexdigest()
    return config / 'baraggan' / 'modulos' / key


def _digest(module):
    if not module.is_file() or not module.resolve().is_relative_to(project.ROOT.resolve()):
        raise ValueError(f'Módulo ausente ou fora do projeto: {module}. Compile com build --module.')
    with module.open('rb') as stream:
        digest = hashlib.sha256()
        while chunk := stream.read(1024 * 1024):
            digest.update(chunk)
        return digest.hexdigest()


def trust_source():
    """Confia no código-fonte do módulo do projeto. Só `build --module` chama esta função; `module-trust` não a concede. A confiança é local e presa ao caminho do projeto."""
    _approval(project.native_module()).with_suffix('.fonte').touch()


def trusted_source():
    module = project.native_module()
    return bool(module) and _approval(module).with_suffix('.fonte').is_file() \
        and (project.ROOT / 'nativo' / 'CMakeLists.txt').is_file()


def approve(args):
    module = project.native_module()
    if not module:
        raise ValueError('O projeto não declara modulo em projeto.json. Defina o nome do módulo antes de autorizá-lo.')
    digest = _digest(module)
    target = _approval(module)
    target.parent.mkdir(parents=True, exist_ok=True)
    target.write_text(digest, encoding='ascii')
    return dict(modulo=str(module), sha256=digest)


def verify(module):
    digest = _digest(module)
    target = _approval(module)
    if not target.is_file() or target.read_text(encoding='ascii') != digest:
        raise ValueError(f'Módulo não autorizado: {module}. Execute module-trust no projeto somente se confiar neste binário.')


def _check_build(module):
    """Recusa módulo compilado contra outra engine. Sem STAMP/EXE ou com cabeçalho mais novo que o executável, a checagem em C++ decide."""
    if not STAMP.is_file() or not EXE.is_file() or STAMP.stat().st_mtime_ns > EXE.stat().st_mtime_ns:
        return
    match = re.search(rb'BARAGGAN_BUILD "([0-9a-f]{64})"', STAMP.read_bytes())
    if match and match.group(1) not in module.read_bytes():
        raise ValueError(f'O módulo do projeto é de outra compilação da engine: {module}. Se confiar no código do projeto, execute ./engine/run --project "{project.ROOT}" build --module.')


def arguments():
    module = project.native_module()
    if not module:
        return []
    verify(module)
    _check_build(module)
    return ['--modulo', str(module)]
