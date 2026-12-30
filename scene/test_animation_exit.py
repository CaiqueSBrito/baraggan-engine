"""Sair do editor, voltar aos Projetos e desfazer com a cena e um controlador de animação alterados.

Aciona os diálogos e atalhos do editor contra uma sessão de autoria falsa. Sem janela nem GPU; liga a prova aos objetos
de engine/build: compile a engine antes.
Rodar: `python3 tools/monitor.py run -- env PYTHONPATH=engine/scene python3 -m unittest test_animation_exit`.
"""
import os
from pathlib import Path
import shlex
import subprocess
from tempfile import TemporaryDirectory
import unittest

import probes

MAIN = 'CMakeFiles/vigilia-engine.dir/src/app/main.cpp.o'


class SaidaComControlador(unittest.TestCase):
    def test_saidas_e_historico(self):
        env = probes.environment()
        command = [*probes.template(MAIN, env), '-iquote', str(probes.ENGINE / 'src')]

        def ninja(*args):
            return subprocess.run(['ninja', '-t', *args], cwd=probes.BUILD, env=env, capture_output=True, text=True,
                                  check=True).stdout

        # O comando de ligação do jogo, com a prova no lugar de main.cpp.
        words = shlex.split(ninja('commands', 'vigilia-engine').splitlines()[-1])
        link = words[words.index('&&') + 1:]
        link = link[:link.index('&&')]
        # Um cabeçalho mais novo que os objetos mudaria o tamanho das classes entre a prova e eles.
        stale, built = set(), 0
        for line in ninja('deps', *(word for word in link if word.endswith('.o') and word != MAIN)).splitlines():
            if line and not line.startswith(' '):
                built = (probes.BUILD / line.split(': ', 1)[0]).stat().st_mtime_ns
            elif line:
                source = probes.BUILD / line.strip()
                if not source.is_file() or source.stat().st_mtime_ns > built:
                    stale.add(str(source))
        if stale:
            self.skipTest('engine/build desatualizada; compile a engine antes desta sonda. Mudaram: ' +
                          ', '.join(sorted(stale)))
        with TemporaryDirectory() as tmp:
            exe = Path(tmp) / 'animation_exit_probe'
            [probe] = probes.compile_all(Path(tmp) / 'objetos', [(command, 'tests/native/animation_exit_probe.cpp')], env)
            link[link.index(MAIN)] = str(probe)
            link[link.index('-o') + 1] = str(exe)
            subprocess.run(link, cwd=probes.BUILD, env=env, check=True)
            # O editor lê a disposição dos painéis da pasta do usuário: aqui, uma vazia.
            done = subprocess.run([exe], env=os.environ | dict(HOME=tmp, XDG_CONFIG_HOME=tmp), capture_output=True,
                                  text=True, timeout=120)
            self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
            print(done.stdout, end='')


if __name__ == '__main__':
    unittest.main()
