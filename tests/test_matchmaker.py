"""The matchmaking server with players on different versions of the game (server/matchmaker.py)."""

import importlib.util
import os
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SPEC = importlib.util.spec_from_file_location('matchmaker', os.path.join(ROOT, 'server', 'matchmaker.py'))
matchmaker = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(matchmaker)


class Wire:
    """The server's socket: keeps what each player was sent."""

    def __init__(self):
        self.sent = {}

    def sendto(self, data, addr):
        self.sent.setdefault(addr, []).append(data.decode('latin-1'))


class MatchmakerTest(unittest.TestCase):
    def setUp(self):
        self.server = matchmaker.Matchmaker()
        self.wire = Wire()
        self.server.connection_made(self.wire)
        self.ports = iter(range(1, 100))

    def player(self, name, game=None, disc='d15c'):
        addr = ('127.0.0.1', next(self.ports))
        self.say(addr, 'HELLO 1 %s %s%s' % (disc, name, ' ' + game if game else ''))
        self.assertTrue(self.heard(addr, 'WELCOME'))
        return addr

    def say(self, addr, text):
        self.server.datagram_received(('BBMM ' + text).encode(), addr)

    def heard(self, addr, word):
        return [t[5:] for t in self.wire.sent.get(addr, []) if t.startswith('BBMM ' + word)]

    def test_quick_play_pairs_the_same_game_only(self):
        old, new, other = self.player('old'), self.player('new', 'aaaa'), self.player('other', 'bbbb')
        for p in (old, new, other):
            self.say(p, 'QUICK')
        self.assertFalse(self.heard(old, 'MATCH') + self.heard(new, 'MATCH') + self.heard(other, 'MATCH'))
        new2 = self.player('new2', 'aaaa')
        self.say(new2, 'QUICK')
        self.assertTrue(self.heard(new2, 'MATCH') and self.heard(new, 'MATCH'))
        self.assertFalse(self.heard(old, 'MATCH') + self.heard(other, 'MATCH'))

    def test_players_on_older_versions_still_meet(self):
        a, b = self.player('a'), self.player('b')
        self.say(a, 'QUICK')
        self.say(b, 'QUICK')
        self.assertIn('b', self.heard(a, 'MATCH')[0])
        c, d = self.player('c'), self.player('d')
        self.say(c, 'KOTH -')
        self.say(d, 'KOTH -')
        self.assertTrue(self.heard(c, 'MATCH') and self.heard(d, 'MATCH'))

    def test_a_room_says_why_it_turns_a_player_away(self):
        host, other, friend = self.player('host', 'aaaa'), self.player('other'), self.player('friend', 'aaaa')
        self.say(host, 'CREATE')
        code = self.heard(host, 'ROOM')[0].split()[1]
        self.say(other, 'JOIN ' + code)
        self.assertIn('version', self.heard(other, 'ERROR')[0])
        self.say(friend, 'JOIN ' + code)
        self.assertTrue(self.heard(host, 'MATCH') and self.heard(friend, 'MATCH'))

    def test_hills(self):
        a, b, old = self.player('a', 'aaaa'), self.player('b', 'aaaa'), self.player('old')
        self.say(old, 'KOTH -')
        self.say(a, 'KOTH -')
        self.assertFalse(self.heard(a, 'MATCH') + self.heard(old, 'MATCH'))   # a public hill each
        self.say(b, 'KOTH -')
        match = self.heard(a, 'MATCH')[0].split()
        self.say(a, 'RESULT %s 1 80000003' % match[1])
        self.assertEqual(len(self.heard(b, 'MATCH')), 2)                      # the loser waited, and is up again
        self.assertEqual(self.heard(b, 'MATCH')[1].split()[2], '0')           # the winner is king
        self.assertEqual(self.heard(b, 'MATCH')[1].split()[-1], '80000003')
        self.say(a, 'LEAVE')
        self.say(b, 'LEAVE')
        self.say(a, 'KOTH ABCDEF')
        self.say(old, 'KOTH ABCDEF')
        self.assertIn('version', self.heard(old, 'ERROR')[0])
        self.say(b, 'KOTH ABCDEF')
        self.assertEqual(len(self.heard(b, 'MATCH')), 3)
        self.say(a, 'BYE')
        self.say(b, 'BYE')
        self.say(old, 'KOTH ABCDEF')                                          # an empty hill is anyone's
        self.assertEqual(len(self.heard(old, 'ERROR')), 1)


if __name__ == '__main__':
    unittest.main()
