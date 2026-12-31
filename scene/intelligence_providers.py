"""Transporte restrito para respostas estruturadas dos provedores aprovados."""
import http.client
import json
import math
import os
from dataclasses import dataclass
from types import MappingProxyType


_LIMIT = 256 * 1024
_MAX_DEPTH = 64


@dataclass(frozen=True)
class Route:
    model: str
    host: str
    path: str
    credential: str
    input_token_ceiling: int = 1_047_576


ROUTES = MappingProxyType({
    'openai': Route('gpt-4.1-mini-2025-04-14', 'api.openai.com',
                    '/v1/responses', 'OPENAI_API_KEY'),
    'openrouter': Route('openai/gpt-4.1-mini', 'openrouter.ai',
                        '/api/v1/chat/completions', 'OPENROUTER_API_KEY'),
})


@dataclass(frozen=True)
class Reply:
    document: dict
    input_tokens: int | None
    output_tokens: int | None


class ProviderError(Exception):
    def __init__(self, code: str, retryable: bool = False, usage: tuple = (None, None)):
        self.code = code
        self.retryable = retryable
        self.usage = usage  # Tokens de entrada e saída, quando a resposta recusada os informou.
        super().__init__(code)


def _object(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError('duplicate key')
        result[key] = value
    return result


def _constant(_value):
    raise ValueError('nonfinite number')


def _decode(data):
    if not isinstance(data, bytes) or len(data) > _LIMIT:
        raise ValueError('invalid size')
    value = json.loads(data.decode('utf-8'), object_pairs_hook=_object,
                       parse_constant=_constant)
    if not isinstance(value, dict):
        raise ValueError('expected object')
    pending = [(value, 1)]
    while pending:
        item, depth = pending.pop()
        if depth > _MAX_DEPTH:
            raise ValueError('excessive depth')
        if isinstance(item, float) and not math.isfinite(item):
            raise ValueError('nonfinite number')
        if isinstance(item, dict):
            pending.extend((child, depth + 1) for child in item.values())
        elif isinstance(item, list):
            pending.extend((child, depth + 1) for child in item)
    return value


def _encode(body):
    return json.dumps(body, ensure_ascii=False, allow_nan=False, separators=(',', ':')).encode('utf-8')


def _transport(route, body):
    config = ROUTES[route]
    credential = os.environ.get(config.credential)
    if not credential:
        raise ProviderError('credential_missing')
    connection = None
    try:
        payload = _encode(body)
        connection = http.client.HTTPSConnection(config.host, timeout=20)
        connection.request('POST', config.path, body=payload, headers={
            'Authorization': 'Bearer ' + credential,
            'Content-Type': 'application/json',
        })
        response = connection.getresponse()
        return response.status, response.read(_LIMIT + 1)
    except (OSError, http.client.HTTPException):
        raise ProviderError('provider_transport') from None
    finally:
        if connection is not None:
            connection.close()


def _usage(envelope, route, limit):
    usage = envelope.get('usage')
    if not isinstance(usage, dict):
        return None, None
    keys = ('input_tokens', 'output_tokens') if route == 'openai' else (
        'prompt_tokens', 'completion_tokens')
    inputs, outputs = (usage.get(key) for key in keys)
    if (type(inputs) is not int or type(outputs) is not int or
            not 0 <= inputs <= ROUTES[route].input_token_ceiling or
            not 0 <= outputs <= limit):
        return None, None
    return inputs, outputs


def _content(envelope, route):
    config = ROUTES[route]
    if route == 'openai':
        if envelope.get('model') != config.model:
            raise ProviderError('provider_contract')
        if envelope.get('status') == 'incomplete':
            raise ProviderError('provider_incomplete')
        if envelope.get('status') != 'completed':
            raise ProviderError('provider_contract')
        output = envelope.get('output')
        if not isinstance(output, list) or len(output) != 1 or not isinstance(output[0], dict):
            raise ProviderError('provider_contract')
        message = output[0]
        if message.get('type') != 'message' or message.get('role') != 'assistant':
            raise ProviderError('provider_contract')
        if message.get('refusal'):
            raise ProviderError('provider_refused')
        parts = message.get('content')
        if not isinstance(parts, list):
            raise ProviderError('provider_contract')
        if any(isinstance(part, dict) and (part.get('type') == 'refusal' or part.get('refusal')) for part in parts):
            raise ProviderError('provider_refused')
        if len(parts) != 1 or not isinstance(parts[0], dict) or parts[0].get('type') != 'output_text':
            raise ProviderError('provider_contract')
        text = parts[0].get('text')
    else:
        if (envelope.get('model') not in (config.model, ROUTES['openai'].model) or
                envelope.get('provider') != 'OpenAI'):
            raise ProviderError('provider_contract')
        choices = envelope.get('choices')
        if not isinstance(choices, list) or len(choices) != 1 or not isinstance(choices[0], dict):
            raise ProviderError('provider_contract')
        choice = choices[0]
        message = choice.get('message')
        if not isinstance(message, dict) or message.get('role') != 'assistant' or message.get('tool_calls') or message.get('function_call'):
            raise ProviderError('provider_contract')
        if choice.get('finish_reason') == 'content_filter' or message.get('refusal'):
            raise ProviderError('provider_refused')
        if choice.get('finish_reason') == 'length':
            raise ProviderError('provider_incomplete')
        if choice.get('finish_reason') != 'stop':
            raise ProviderError('provider_contract')
        text = message.get('content')
    if not isinstance(text, str):
        raise ProviderError('provider_contract')
    return text


def _body(route, instructions, content, schema, max_output_tokens):
    config = ROUTES[route]
    if route == 'openai':
        return {'model': config.model, 'instructions': instructions, 'input': content,
                'max_output_tokens': max_output_tokens, 'store': False,
                'text': {'format': {'type': 'json_schema', 'name': 'intelligence_proposal',
                                    'strict': True, 'schema': schema}}}
    return {'model': config.model,
            'messages': [{'role': 'system', 'content': instructions},
                         {'role': 'user', 'content': content}],
            'max_tokens': max_output_tokens, 'stream': False,
            'provider': {'only': ['openai'], 'allow_fallbacks': False,
                         'require_parameters': True},
            'response_format': {'type': 'json_schema', 'json_schema': {
                'name': 'intelligence_proposal', 'strict': True, 'schema': schema}}}


def input_ceiling(route: str, *, instructions: str, content: str, schema: dict, max_output_tokens: int) -> int:
    # Um token cobre ao menos um byte; o dobro e a folga cobrem o que o provedor acrescenta ao descrever o esquema.
    size = len(_encode(_body(route, instructions, content, schema, max_output_tokens)))
    return min(ROUTES[route].input_token_ceiling, 2 * size + 4096)


def request(route: str, *, instructions: str, content: str, schema: dict,
            max_output_tokens: int, transport=None) -> Reply:
    if (not isinstance(route, str) or route not in ROUTES or
            not isinstance(instructions, str) or not isinstance(content, str) or
            not isinstance(schema, dict) or type(max_output_tokens) is not int or
            not 1 <= max_output_tokens <= 4096 or
            (transport is not None and not callable(transport))):
        raise ProviderError('invalid_request')
    body = _body(route, instructions, content, schema, max_output_tokens)
    try:
        status, data = (_transport if transport is None else transport)(route, body)
    except ProviderError:
        raise
    except Exception:
        raise ProviderError('provider_transport') from None
    if status != 200:
        raise ProviderError('provider_http')
    try:
        envelope = _decode(data)
    except (ValueError, UnicodeError, RecursionError):
        raise ProviderError('provider_contract') from None
    text = _content(envelope, route)
    usage = _usage(envelope, route, max_output_tokens)
    try:
        document = _decode(text.encode('utf-8'))
    except (ValueError, UnicodeError, RecursionError):
        raise ProviderError('provider_output_invalid', retryable=True, usage=usage) from None
    return Reply(document, *usage)
