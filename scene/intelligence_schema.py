"""Catálogo cognitivo restrito e caminhos de autoria, sem execução de nós."""
from dataclasses import dataclass
from functools import cache
from pathlib import Path
from types import MappingProxyType
from typing import Mapping

import blueprint
import project
from structure import Invalid

FORMAT = 1


@dataclass(frozen=True, slots=True)
class Capability:
    category: str
    owner: str
    limit: str


_CAPABILITIES = {
    'npc.andar': Capability('acoes', 'Machine/Navigator', 'O próprio NPC; lugar conhecido ou última posição percebida; aceitar o pedido não é chegar.'),
    'npc.falar': Capability('acoes', 'Machine/StoryState', 'O próprio NPC; variante revisada; iniciar a fala não concede informação.'),
    'npc.andando': Capability('condicoes', 'Machine', 'Somente a locomoção do próprio NPC.'),
    'pessoa.estado': Capability('condicoes', 'People', 'Somente o estado corporal do próprio indivíduo.'),
    'relogio.entre': Capability('condicoes', 'Clock', 'Horário acessível ao próprio indivíduo; não adianta o relógio.'),
    'npc.expressao': Capability('efeitos', 'Machine/Actors', 'Expressão do próprio NPC; sem consequência de gameplay.'),
    'animacao.parametro': Capability('efeitos', 'Machine/Actors', 'Parâmetro do controlador vinculado do próprio NPC; aceitação não conclui a ação.'),
}


def source_directory() -> Path:
    return project.ROOT / 'inteligencia'


def package_path() -> Path:
    return project.BUILD / 'inteligencia.vig'


@cache
def catalog() -> Mapping[str, Capability]:
    native = blueprint.catalog()
    kinds = {'acoes': 'action', 'condicoes': 'value', 'efeitos': 'action'}
    for identifier, capability in _CAPABILITIES.items():
        if identifier not in native or native[identifier].get('kind') != kinds[capability.category]:
            raise Invalid(identifier, 'catalogo', 'vínculo nativo ausente ou incompatível',
                          'Revise o catálogo cognitivo antes de usar esta capacidade', code='native_binding_invalid')
    return MappingProxyType(_CAPABILITIES)
