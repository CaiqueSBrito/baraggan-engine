"""Adapta registradores argparse para descoberta e execução pelo BAR."""
import argparse


class Parser(argparse.ArgumentParser):
    def __init__(self, *args, **kwargs):
        kwargs['allow_abbrev'] = False
        super().__init__(*args, **kwargs)

    def error(self, message):
        raise ValueError(message)


class Adapter:
    def __init__(self, register, normalizer=None):
        self.parser = Parser(prog='./bar')
        register(self.parser.add_subparsers(dest='command', required=True))
        self.normalizer = normalizer
        self.nodes = {}
        self.commands = {}
        self._discover(self.parser, '')

    def _discover(self, parser, prefix):
        for action in parser._actions:
            if not isinstance(action, argparse._SubParsersAction):
                continue
            descriptions = {item.dest: item.help for item in action._choices_actions}
            for name, child in action.choices.items():
                path = f'{prefix} {name}'.strip()
                self.nodes[path] = child
                description = descriptions.get(name)
                if not description:
                    description = next((descriptions.get(key) for key, node in action.choices.items()
                                        if node is child and descriptions.get(key)), None)
                self.commands[path] = description or self._format(child, path, usage=True).strip()
                self._discover(child, path)

    @staticmethod
    def _format(parser, name, *, usage=False):
        previous = parser.prog
        try:
            parser.prog = f'./bar {name}'
            return parser.format_usage() if usage else parser.format_help()
        finally:
            parser.prog = previous

    def help(self, name):
        return self._format(self.nodes[name], name)

    def execute(self, argv, *, as_json):
        args = self.parser.parse_args(argv)
        args.json = as_json
        result = args.handler(args)
        if self.normalizer is not None:
            result = self.normalizer(args, result)
        if isinstance(result, str):
            return result
        if not isinstance(result, dict):
            return dict(ok=True, data=result)
        if 'ok' in result:
            return result
        return dict(ok=True) | result
