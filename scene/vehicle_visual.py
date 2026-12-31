"""Preparo visual do veículo do projeto: o que o pacote diz dele e o que distingue o que anda."""
import project
import vehicle

LAMPS = ('farol', 'freio', 're')  # Tipos de peça que são lentes acesas.
LENS = 32  # Byte 47 da lente acesa; shaders/room.frag.slang.


def drivable(truck):
    """O veículo sai do lugar: vai na parte residente do pacote, sem colisor nem sombra assados."""
    return truck is not None and truck.driving is not None


def shape(truck, origin):
    """Resumo de tudo o que a malha residente usa; None sem veículo que anda.

    Pivôs, eixos, cursos, volume e condução são só dados do pacote e ficam fora."""
    if not drivable(truck):
        return None
    import bake  # Local: bake importa este módulo.
    return bake.digest((project.MODELS / truck.resource).read_bytes(), truck.resource,
                       [a + b for a, b in zip(origin, truck.position)], sorted(truck.glass),
                       [[part.node, part.kind in LAMPS] for part in truck.parts])


def package(truck, origin):
    """Chaves do veículo nos dados do pacote; `origin` é a casa onde ele está."""
    data = dict(vehicle=vehicle.table(truck, origin))
    if profile := vehicle.profile(truck, origin):
        data['vehicle_profile'] = profile
    return data
