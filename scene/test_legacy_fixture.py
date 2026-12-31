"""Projeto sem mundo para os testes: planta e bairro separados, como os projetos menores continuam sendo."""
import json
import os
from pathlib import Path
import shutil
from tempfile import TemporaryDirectory
import unittest
from unittest import mock

SOURCE = Path(__file__).resolve().parents[2] / 'projeto'


def build(root):
    """Monta em `root` um projeto de casa e bairro com o conteúdo do projeto de exemplo, sem o mundo."""
    for item in SOURCE.iterdir():
        if item.name == 'clima':
            # O catálogo só é válido dentro do próprio projeto, sem alias para a origem.
            shutil.copytree(item, root / item.name)
        elif item.name not in ('projeto.json', 'cenas', 'ocorrencias', '.umbra', 'exportado'):
            (root / item.name).symlink_to(item)
    manifest = json.loads((SOURCE / 'projeto.json').read_text(encoding='utf-8'))
    manifest.pop('mundo', None)
    manifest.update(planta='plan.json', bairro='district.json')
    (root / 'projeto.json').write_text(json.dumps(manifest, ensure_ascii=False), encoding='utf-8')
    scenes = root / 'cenas'
    scenes.mkdir()
    for name in ('plan.json', 'district.json'):
        shutil.copyfile(SOURCE / 'cenas' / name, scenes / name)
    shutil.copytree(SOURCE / 'cenas' / 'plantas', scenes / 'plantas')
    (scenes / 'imports').symlink_to(SOURCE / 'cenas' / 'imports')
    cases = root / 'ocorrencias'
    cases.mkdir()
    # A primeira ocorrência acontece na planta principal; a casa dela fica na origem nos dois referenciais.
    first = json.loads((SOURCE / 'ocorrencias' / f'{manifest["ocorrencia_inicial"]}.json').read_text(encoding='utf-8'))
    first['local'] = {'planta': 'plan.json'}
    (cases / f'{first["id"]}.json').write_text(json.dumps(first, ensure_ascii=False, indent=2) + '\n', encoding='utf-8')
    return root


def use():
    """Chamado em `setUpModule`: o projeto ativo do módulo passa a ser o legado, também nos subprocessos."""
    temp = TemporaryDirectory(prefix='legado-')
    unittest.addModuleCleanup(temp.cleanup)
    patch = mock.patch.dict(os.environ, {'UMBRA_PROJECT': str(build(Path(temp.name).resolve()))})
    patch.start()
    unittest.addModuleCleanup(patch.stop)
