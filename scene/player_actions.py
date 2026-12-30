"""Ações do jogador de um projeto (`studio.actions`): trocam a tecla de uma de fábrica ou criam outra.

As de fábrica estão em src/gameplay/case_actions.hpp; quem as junta no jogo é src/gameplay/player_actions.cpp."""
from functools import cache
from pathlib import Path
import re
import string

from structure import Invalid

_TABLE = Path(__file__).resolve().parents[1] / 'src/gameplay/case_actions.hpp'
_ROW = re.compile(r'\s*\{"([^"]+)", SDL_SCANCODE_(\w+), (true|false), (true|false), (?:"([^"]*)"|nullptr)')
_IDENT = re.compile(r'[a-z0-9]+(-[a-z0-9]+)*')
# As que o controle também sabe escrever (src/platform/gamepad.cpp). W, A, S e D andam.
KEYS = (*(c for c in string.ascii_uppercase if c not in 'WASD'), *string.digits, *(f'F{n}' for n in range(1, 10)), 'Tab', 'Enter')
BUTTONS = ('X', 'R3', 'RT', 'Cima', 'Baixo', 'Esquerda', 'Direita', 'Voltar')
# O jogo as atende sem regra nenhuma, cada uma na sua tecla.
FIXED = ('interact', 'flashlight', 'drag')
SHARED = 'E'  # Usar, conversar e receber dividem a tecla: o alvo na mira decide.
_FIELDS = ('rotulo', 'tecla', 'shift', 'segurar', 'controle')


@cache
def factory():
    """{ID: {tecla, shift, segurar, rotulo}} das ações de fábrica, na ordem da tabela."""
    names = {'TAB': 'Tab', 'RETURN': 'Enter', 'LEFTBRACKET': '[', 'RIGHTBRACKET': ']'}
    rows = map(_ROW.match, _TABLE.read_text(encoding='utf-8').splitlines())
    return {row[1]: dict(tecla=names.get(row[2], row[2]), shift=row[3] == 'true', segurar=row[4] == 'true', rotulo=row[5] or '')
            for row in rows if row}


def validate(table):
    """Confere cada ação e a tecla dela contra as outras deste projeto."""
    if not isinstance(table, dict):
        raise Invalid('ações', 'actions', 'bloco inválido', 'Informe um mapa de ações')
    for ident, item in table.items():
        def refuse(field, cause, fix):
            raise Invalid(ident, f'actions.{field}' if field else 'actions', cause, fix)
        if not isinstance(ident, str) or not _IDENT.fullmatch(ident) or len(ident) > 32:
            refuse('', 'id inválido', 'Use letras minúsculas, números e hífens, até 32 caracteres')
        if ident in FIXED:
            refuse('', 'esta ação tem tecla fixa', 'Crie outra ação, com outro id')
        if not isinstance(item, dict):
            refuse('', 'registro inválido', 'Informe um mapa de campos')
        for field in item:
            if field not in _FIELDS:
                refuse(field, 'campo desconhecido', f'Use {", ".join(_FIELDS)}')
        name = item.get('rotulo')
        if not isinstance(name, str) or not name.strip() or len(name) > 60:
            refuse('rotulo', 'nome ausente, vazio ou com mais de 60 letras', 'Informe o nome como aparece no guia')
        if item.get('tecla') not in KEYS:
            refuse('tecla', 'tecla desconhecida', 'Use uma letra menos W, A, S e D, 0 a 9, F1 a F9, Tab ou Enter')
        for field in ('shift', 'segurar'):
            if not isinstance(item.get(field, False), bool):
                refuse(field, 'valor inválido', 'Use verdadeiro ou falso')
        if item.get('shift') and 'controle' not in item:
            refuse('controle', 'uma ação com Shift precisa de botão no controle', f'Use {", ".join(BUTTONS)}')
        if 'controle' in item and item['controle'] not in BUTTONS:
            refuse('controle', 'botão desconhecido', f'Use {", ".join(BUTTONS)}')

    chords, buttons = {}, {}
    for ident, item in (factory() | table).items():
        chords.setdefault((item['tecla'], item.get('shift', False)), []).append(ident)
        if button := item.get('controle'):
            buttons.setdefault(button, []).append(ident)
    for ident, item in table.items():
        chord = item['tecla'], item.get('shift', False)
        if chord[0] != SHARED and (other := next((o for o in chords[chord] if o != ident), None)):
            raise Invalid(ident, 'actions.tecla', f'a tecla {"Shift+" * chord[1]}{chord[0]} já é de "{other}"',
                          f'Escolha outra tecla ou troque a de "{other}" também')
        if other := next((o for o in buttons.get(item.get('controle'), ()) if o != ident), None):
            raise Invalid(ident, 'actions.controle', f'o botão {item["controle"]} já é de "{other}"', 'Escolha outro botão')
