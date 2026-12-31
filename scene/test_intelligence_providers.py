import json
import unittest
from unittest.mock import patch

import intelligence_providers as providers


SCHEMA = {'type': 'object', 'properties': {}, 'additionalProperties': False}


def envelope(route, text='{"accepted":true}'):
    if route == 'openai':
        return {'model': 'gpt-4.1-mini-2025-04-14', 'status': 'completed',
                'output': [{'type': 'message', 'role': 'assistant',
                            'content': [{'type': 'output_text', 'text': text}]}],
                'usage': {'input_tokens': 12, 'output_tokens': 8}}
    return {'model': 'openai/gpt-4.1-mini', 'provider': 'OpenAI',
            'choices': [{'finish_reason': 'stop', 'message': {
                'role': 'assistant', 'content': text, 'refusal': None}}],
            'usage': {'prompt_tokens': 12, 'completion_tokens': 8}}


def encoded(value):
    return json.dumps(value).encode('utf-8')


class ProviderTests(unittest.TestCase):
    def invoke(self, route, payload, status=200):
        calls = []

        def transport(actual_route, body):
            calls.append((actual_route, body))
            return status, payload if isinstance(payload, bytes) else encoded(payload)

        try:
            return providers.request(route, instructions='instruction', content='content',
                                     schema=SCHEMA, max_output_tokens=64,
                                     transport=transport), calls
        finally:
            self.assertEqual(len(calls), 1)

    def assert_error(self, code, route, payload, status=200):
        with self.assertRaises(providers.ProviderError) as caught:
            self.invoke(route, payload, status)
        self.assertEqual(str(caught.exception), code)
        self.assertEqual(caught.exception.code, code)
        self.assertEqual(caught.exception.retryable, code == 'provider_output_invalid')

    def test_falsey_transport_does_not_use_network(self):
        class FalseyTransport:
            def __init__(self):
                self.calls = 0

            def __bool__(self):
                return False

            def __call__(self, route, body):
                self.calls += 1
                return 200, encoded(envelope(route))

        transport = FalseyTransport()
        with patch.object(providers, '_transport', side_effect=AssertionError('transporte real chamado')) as real:
            reply = providers.request('openai', instructions='instruction', content='content',
                                      schema=SCHEMA, max_output_tokens=64,
                                      transport=transport)
        self.assertEqual(reply.document, {'accepted': True})
        self.assertEqual(transport.calls, 1)
        real.assert_not_called()

    def test_protocols(self):
        for route, host, path in (
                ('openai', 'api.openai.com', '/v1/responses'),
                ('openrouter', 'openrouter.ai', '/api/v1/chat/completions')):
            with self.subTest(route=route):
                config = providers.ROUTES[route]
                self.assertEqual((config.host, config.path, config.input_token_ceiling),
                                 (host, path, 1_047_576))
                reply, calls = self.invoke(route, envelope(route))
                self.assertEqual((reply.document, reply.input_tokens, reply.output_tokens),
                                 ({'accepted': True}, 12, 8))
                self.assertEqual(calls[0][0], route)
                body = calls[0][1]
                if route == 'openai':
                    expected = {'model': 'gpt-4.1-mini-2025-04-14',
                                'instructions': 'instruction', 'input': 'content',
                                'max_output_tokens': 64, 'store': False,
                                'text': {'format': {'type': 'json_schema',
                                    'name': 'intelligence_proposal', 'strict': True,
                                    'schema': SCHEMA}}}
                else:
                    expected = {'model': 'openai/gpt-4.1-mini', 'messages': [
                        {'role': 'system', 'content': 'instruction'},
                        {'role': 'user', 'content': 'content'}],
                        'max_tokens': 64, 'stream': False,
                        'provider': {'only': ['openai'], 'allow_fallbacks': False,
                                     'require_parameters': True},
                        'response_format': {'type': 'json_schema', 'json_schema': {
                            'name': 'intelligence_proposal', 'strict': True, 'schema': SCHEMA}}}
                self.assertEqual(body, expected)

    def test_input_ceiling_follows_the_sent_body_up_to_the_window(self):
        for route in providers.ROUTES:
            with self.subTest(route=route):
                _, calls = self.invoke(route, envelope(route))
                options = dict(instructions='instruction', schema=SCHEMA, max_output_tokens=64)
                sent = len(json.dumps(calls[0][1], ensure_ascii=False, separators=(',', ':')).encode('utf-8'))
                small = providers.input_ceiling(route, content='content', **options)
                self.assertEqual(small, 2 * sent + 4096)
                # Cada acento ocupa dois bytes no pedido.
                self.assertEqual(providers.input_ceiling(route, content='content' + 'ã' * 100, **options), small + 400)
                self.assertEqual(providers.input_ceiling(route, content='x' * 600_000, **options),
                                 providers.ROUTES[route].input_token_ceiling)

    def test_model_and_provider_mismatch(self):
        for route in providers.ROUTES:
            value = envelope(route)
            value['model'] = 'other'
            self.assert_error('provider_contract', route, value)
        value = envelope('openrouter')
        value['provider'] = 'Other'
        self.assert_error('provider_contract', 'openrouter', value)
        value = envelope('openrouter')
        value['model'] = 'gpt-4.1-mini-2025-04-14'
        reply, _ = self.invoke('openrouter', value)
        self.assertEqual(reply.document, {'accepted': True})

    def test_envelope_and_output_json_are_distinct(self):
        for route in providers.ROUTES:
            for raw in (b'{', b'{"x":1,"x":2}', b'{"x":1e999}',
                        b'\xff', b'[]', b' ' * (256 * 1024 + 1)):
                with self.subTest(route=route, raw=raw[:20]):
                    self.assert_error('provider_contract', route, raw)
            for text in ('not json', '{"a":1,"a":2}', '{"x":NaN}',
                         '{"x":1e999}', '[]', '{"x":' + '[' * 70 + '0' + ']' * 70 + '}'):
                with self.subTest(route=route, text=text[:20]):
                    self.assert_error('provider_output_invalid', route, envelope(route, text))

    def test_incomplete_refusal_and_shapes(self):
        value = envelope('openai')
        value['status'] = 'incomplete'
        self.assert_error('provider_incomplete', 'openai', value)
        value = envelope('openai')
        value['output'][0]['content'] = [{'type': 'refusal', 'refusal': 'private'}]
        self.assert_error('provider_refused', 'openai', value)
        value = envelope('openai')
        value['output'][0]['content'].append({'type': 'output_text', 'text': '{}'})
        self.assert_error('provider_contract', 'openai', value)
        for finish, code in (('length', 'provider_incomplete'),
                             ('content_filter', 'provider_refused'),
                             ('tool_calls', 'provider_contract')):
            value = envelope('openrouter')
            value['choices'][0]['finish_reason'] = finish
            self.assert_error(code, 'openrouter', value)
        value = envelope('openrouter')
        value['choices'][0]['message']['refusal'] = 'private'
        self.assert_error('provider_refused', 'openrouter', value)
        value = envelope('openrouter')
        value['choices'][0]['message']['tool_calls'] = [{'id': 'tool'}]
        self.assert_error('provider_contract', 'openrouter', value)

    def test_http_and_ambiguous_transport_are_sanitized(self):
        for status in (301, 400, 401, 403, 404, 429, 500, 503):
            self.assert_error('provider_http', 'openai', b'private response', status)
        calls = []

        def failed(route, body):
            calls.append(route)
            raise OSError('private network detail')

        with self.assertRaises(providers.ProviderError) as caught:
            providers.request('openai', instructions='private', content='private',
                              schema=SCHEMA, max_output_tokens=64, transport=failed)
        self.assertEqual(calls, ['openai'])
        self.assertEqual(str(caught.exception), 'provider_transport')
        self.assertFalse(caught.exception.retryable)
        self.assertIsNone(caught.exception.__cause__)

    def test_usage_invalid_is_not_returned(self):
        for route in providers.ROUTES:
            for usage in (None, {}, {'input_tokens': -1, 'output_tokens': 4},
                          {'prompt_tokens': True, 'completion_tokens': 1},
                          {'input_tokens': 1, 'output_tokens': 65,
                           'prompt_tokens': 1, 'completion_tokens': 65}):
                value = envelope(route)
                value['usage'] = usage
                reply, _ = self.invoke(route, value)
                self.assertEqual((reply.input_tokens, reply.output_tokens), (None, None))

    def test_invalid_request_never_calls_transport(self):
        def transport(*args):
            self.fail('transporte chamado para pedido inválido')

        for route, limit in (('other', 1), ('openai', 0), ('openai', 4097), ('openai', True)):
            with self.subTest(route=route, limit=limit), self.assertRaises(providers.ProviderError):
                providers.request(route, instructions='', content='', schema=SCHEMA,
                                  max_output_tokens=limit, transport=transport)
