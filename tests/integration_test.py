#!/usr/bin/env python3
"""Network-level tests: fragmentation, authorization, integer limits, auction timers."""
import os
import re
import socket
import subprocess
import tempfile
import threading
import time
from pathlib import Path

MESSAGE_NAMES = {'100': 'CONNECTED', '110': 'ITEM_STARTED', '111': 'MEMBER_EVENT', '113': 'ITEM_EVENT', '120': 'NEW_BID', '121': 'CLOSING_NOTICE', '130': 'ITEM_SOLD', '131': 'QUEUE_EMPTY', '200': 'OK', '201': 'ROOM_DATA', '202': 'ITEM_DATA', '400': 'INVALID_REQUEST', '401': 'AUTH_ERROR', '403': 'FORBIDDEN', '404': 'NOT_FOUND', '409': 'INVALID_STATE', '422': 'INVALID_DATA', '501': 'STORAGE_FAILED'}

ROOT = Path(__file__).resolve().parents[1]
BINARY = Path(os.environ.get('AUCTION_SERVER_BIN', str(ROOT / 'build' / 'auction_server')))

# Match the auction wire grammar, not shell quoting (apostrophes are ordinary text).
WIRE_FIELD = r'"(?:[^"\\]|\\["\\])*"|[^ "\\]+'

def wire_fields(line):
    assert re.fullmatch(f'(?:{WIRE_FIELD})(?: (?:{WIRE_FIELD}))*', line), line
    return [re.sub(r'\\(["\\])', r'\1', field[1:-1]) if field.startswith('"') else field
            for field in re.findall(WIRE_FIELD, line)]

def wire_field(value):
    if value and not any(ch in value for ch in ' "\\'):
        return value
    return '"' + value.replace('\\', '\\\\').replace('"', '\\"') + '"'

SPECIAL_USER = """carol'@|"\\"""
SPECIAL_WIRE = wire_field(SPECIAL_USER)
EXTRA_USERS = ('/cancel', '@.-', 'a', 'x' * 1000)

def extra_password(name):
    return 'p' if name == 'a' else 'p' * 1000 if len(name) == 1000 else 'TestPass123'

IP_MODES = {
    'ipv4': ('127.0.0.1', '127.0.0.1'),
    'ipv6': ('::1', '::1'),
    'mixed46': ('127.0.0.1', '::1'),
    'mixed64': ('::1', '127.0.0.1'),
}

def test_host(index=0):
    mode = os.environ.get('AUCTION_TEST_IP_MODE', 'mixed46')
    return IP_MODES[mode][index % 2]

class Peer:
    def __init__(self, port, host=None):
        host = test_host() if host is None else host
        self.socket = socket.create_connection((host, port), timeout=2)
        assert self.socket.family == (socket.AF_INET6 if ':' in host else socket.AF_INET)
        self.socket.settimeout(3)
        self.pending = bytearray()
        self.expect('100 CONNECTED')

    def send(self, line):
        self.socket.sendall((line + '\r\n').encode('utf-8'))

    def send_raw(self, data):
        self.socket.sendall(data)

    def get(self, timeout=3):
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            idx = self.pending.find(b'\n')
            if idx >= 0:
                assert idx > 0 and self.pending[idx-1] == 13, 'Missing CRLF'
                msg = self.pending[:idx-1].decode('ascii')
                assert all(0x20 <= ord(ch) <= 0x7e for ch in msg), msg
                assert len(msg) >= 3 and msg[:3].isdigit() and (len(msg) == 3 or msg[3] == ' '), msg
                fields = wire_fields(msg)
                assert len(fields) >= 2 and MESSAGE_NAMES.get(fields[0]) == fields[1], msg
                if int(fields[0]) >= 400:
                    assert len(fields) == 3 and fields[2], msg
                del self.pending[:idx+1]
                return msg
            self.socket.settimeout(max(0.01, end-time.monotonic()))
            chunk = self.socket.recv(4096)
            if not chunk:
                raise AssertionError('peer unexpectedly closed')
            self.pending += chunk
        raise AssertionError('timeout waiting for message')

    def expect(self, prefix, timeout=3):
        end = time.monotonic() + timeout
        seen = []
        while time.monotonic() < end:
            msg = self.get(end-time.monotonic())
            if msg.startswith(prefix):
                return msg
            seen.append(msg)
        raise AssertionError(f'Expected {prefix}, got {seen}')

    def run(self, cmd, expected='2'):
        self.send(cmd)
        return self.expect(('200 OK ' + cmd.split()[0], '4', '5') if expected == '2' else expected)

    def close(self):
        self.socket.close()

def free_port():
    with socket.socket(socket.AF_INET6, socket.SOCK_STREAM) as s:
        s.setsockopt(socket.IPPROTO_IPV6, socket.IPV6_V6ONLY, 0)
        s.bind(('::', 0))
        return s.getsockname()[1]

def wait_server(port):
    deadline = time.monotonic()+4
    while time.monotonic()<deadline:
        try:
            for host in set((test_host(0), test_host(1))):
                with socket.create_connection((host,port),timeout=0.15):
                    pass
            return
        except OSError:
            time.sleep(0.05)
    raise AssertionError('server did not start')

def start(port, data_dir, env=None):
    p = subprocess.Popen([str(BINARY), '--port', str(port), '--data-dir', data_dir,
                          '--bid-timeout','1', '--notice-gap','1'],
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env=env)
    wait_server(port)
    return p

def main():
    if not os.environ.get('DB_CONN_STR'):
        raise RuntimeError('DB_CONN_STR is required. Run tests/run_postgres_tests.py for an isolated PostgreSQL schema.')
    with tempfile.TemporaryDirectory(prefix='auction-test-') as temp:
        port=free_port()
        server=start(port,temp)
        peers=[]
        try:
            # Use both address families in the same room and auction.
            alice,bob,carol,dave=[Peer(port, test_host(i)) for i in range(4)]
            peers=[alice,bob,carol,dave]
            # Invalid argument counts must fail before authentication or dispatch.
            for cmd in ('', 'UNKNOWN', 'CREATE_ROOM "unterminated',
                        'REGISTER alice', 'LOGIN alice', 'LOGOUT extra', 'CREATE_ROOM',
                        'LIST_ROOMS extra', 'JOIN_ROOM', 'LEAVE_ROOM extra', 'ADD_ITEM A B 1',
                        'LIST_ITEMS extra', 'WITHDRAW_ITEM', 'BID 1', 'BUY_NOW', 'HELP extra', 'EXIT extra'):
                alice.send(cmd)
                assert alice.get() == '400 INVALID_REQUEST "Invalid command or argument count"', cmd
            for username in ('a' * 1001, '"a b"', 'Caf\u00e9', '""'):
                assert alice.run(f'REGISTER {username} TestPass123') == '422 INVALID_DATA "Invalid account format"'
            for password in ('""', 'a' * 1001, '"abc defg"'):
                assert alice.run(f'REGISTER alice {password}') == '422 INVALID_DATA "Invalid account format"'
            line_ending = Peer(port)
            try:
                # Bare LF is rejected; the server sends 400, ignores following commands, then closes.
                line_ending.send_raw(b'HELP\nHELP\r\n')
                assert line_ending.get() == '400 INVALID_REQUEST "Invalid line ending"'
                assert line_ending.socket.recv(1) == b''
            finally:
                line_ending.close()
            # CRLF split across two TCP writes remains valid.
            alice.send_raw(b'HELP\r')
            alice.send_raw(b'\n')
            assert alice.expect('200 OK HELP ') == (
                '200 OK HELP REGISTER LOGIN LOGOUT CREATE_ROOM LIST_ROOMS JOIN_ROOM '
                'LEAVE_ROOM ADD_ITEM LIST_ITEMS WITHDRAW_ITEM BID BUY_NOW HELP EXIT')
            for peer,name in zip(peers,['alice','bob',SPECIAL_USER,'dave']):
                password = 'Test|Pass123' if name == 'dave' else 'TestPass123'
                encoded = wire_field(name)
                assert peer.run(f'REGISTER {encoded} {password}') == f'200 OK REGISTER {encoded}'
                assert peer.run(f'LOGIN {encoded} {password}') == f'200 OK LOGIN {encoded}'
            extra = Peer(port)
            try:
                for name in EXTRA_USERS:
                    encoded = wire_field(name)
                    password = extra_password(name)
                    assert extra.run(f'REGISTER {encoded} {password}') == f'200 OK REGISTER {encoded}'
                    assert extra.run(f'LOGIN {encoded} {password}') == f'200 OK LOGIN {encoded}'
                    assert extra.run('LOGOUT') == '200 OK LOGOUT'
                    assert extra.run(f'REGISTER {encoded} {password}') == '401 AUTH_ERROR "Account already exists"'
            finally:
                extra.close()
            assert alice.run('CREATE_ROOM "Caf\u00e9"', ('4', '5')).startswith('422 INVALID_DATA')
            for name in ('""', 'r' * 1001, '"Room\tA"', 'Room\x7f'):
                assert alice.run(f'CREATE_ROOM {name}') == '422 INVALID_DATA "Invalid room name"'
            for cmd in ('CREATE_ROOM  Room', 'CREATE_ROOM Room '):
                assert alice.run(cmd) == '400 INVALID_REQUEST "Invalid command or argument count"'
            assert alice.run('CREATE_ROOM "Equipment | auction"') == '200 OK CREATE_ROOM 1 "Equipment | auction"'
            assert alice.run('JOIN_ROOM 1',('4', '5')) == '409 INVALID_STATE "Already in a room"'
            assert bob.run('JOIN_ROOM 1') == '200 OK JOIN_ROOM 1 "Equipment | auction"'
            assert alice.expect('111 MEMBER_EVENT 1 JOIN bob')
            assert carol.run('JOIN_ROOM 1').startswith('200 OK JOIN_ROOM')
            assert dave.run('CREATE_ROOM "Other room"').startswith('200 OK CREATE_ROOM 2')
            assert bob.run('JOIN_ROOM 2',('4', '5')) == '409 INVALID_STATE "Already in a room"'
            assert bob.run('ADD_ITEM Bad Test 100000 200000',('4', '5')) == '403 FORBIDDEN "Only the room owner can add items"'
            assert alice.run('ADD_ITEM Bad Test 9999999999999999999999 100000',('4', '5')).startswith('422 INVALID_DATA "Invalid price"')
            assert alice.run('ADD_ITEM Bad Test 100000 90000',('4', '5')).startswith('422 INVALID_DATA "Invalid price"')
            assert alice.run('ADD_ITEM Bad Test 100000 110000') == '422 INVALID_DATA "Invalid price"'
            for name, description in (('""', 'New'), ('x' * 1001, 'New'),
                                      ('Item', '""'), ('Item', 'x' * 1001),
                                      ('Item\x7f', 'New'), ('Item', '"New\ttext"')):
                assert alice.run(f'ADD_ITEM {name} {description} 100000 200000') == '422 INVALID_DATA "Invalid item name or description"'
            item_fields = r'"Laptop Pro" "Used 14\" screen | case A\\B" 100000 200000'
            assert alice.run('ADD_ITEM ' + item_fields) == '200 OK ADD_ITEM 1'
            assert alice.expect('110 ITEM_STARTED 1 1 ') == '110 ITEM_STARTED 1 1 ' + item_fields
            assert alice.run('ADD_ITEM Phone New 50000 90000').startswith('200 OK ADD_ITEM 2')
            assert alice.run('WITHDRAW_ITEM 2') == '200 OK WITHDRAW_ITEM 2'
            assert bob.expect('113 ITEM_EVENT 1 ADD 1 ') == '113 ITEM_EVENT 1 ADD 1 "Laptop Pro"'
            assert bob.expect('113 ITEM_EVENT 1 WITHDRAW 2')
            assert bob.run('LIST_ITEMS') == '200 OK LIST_ITEMS 2 ACTIVE=1'
            assert bob.get() == '202 ITEM_DATA LIST_ITEMS 1 ACTIVE ' + item_fields + ' 100000 - - 0'
            assert bob.get().startswith('202 ITEM_DATA LIST_ITEMS 2 WITHDRAWN ')
            assert alice.run('ADD_ITEM Mouse USB 10000 50000').startswith('200 OK ADD_ITEM 3')
            assert alice.run('WITHDRAW_ITEM 1',('4', '5')) == '409 INVALID_STATE "Item is not queued"'
            for cmd in ('BID 110000', 'BUY_NOW'):
                assert bob.run(cmd) == '400 INVALID_REQUEST "Invalid command or argument count"'
            for cmd in ('BID 0 110000', 'BUY_NOW abc', 'BUY_NOW 2147483648'):
                assert bob.run(cmd) == '422 INVALID_DATA "Invalid item ID"'
            assert bob.run('BUY_NOW 1000000') == '409 INVALID_STATE "Active item changed"'
            assert bob.run('BUY_NOW 3') == '409 INVALID_STATE "Active item changed"'
            assert bob.run('BID 1 105000') == '422 INVALID_DATA "Invalid bid amount"'
            assert bob.run('BID 1 200000') == '422 INVALID_DATA "Invalid bid amount"'
            assert bob.run('BID 1 210000') == '422 INVALID_DATA "Invalid bid amount"'
            assert bob.run('BID 1 9223372036854775808') == '422 INVALID_DATA "Invalid bid amount"'
            assert alice.run('BID 1 110000') == '403 FORBIDDEN "The seller cannot bid on their own item"'
            assert alice.run('BUY_NOW 1') == '403 FORBIDDEN "The seller cannot buy their own item"'
            bob.send_raw(b'BID 1 11')
            time.sleep(0.02)
            bob.send_raw(b'0000\r\n')
            assert bob.expect('200 OK BID 1 110000') == '200 OK BID 1 110000'
            assert carol.run('BID 1 120000') == '200 OK BID 1 120000'
            # Wait through 3 notifications; winner must be most recent highest bidder.
            assert alice.expect(f'120 NEW_BID 1 1 {SPECIAL_WIRE} 120000')
            for count in range(1, 4):
                assert alice.get() == f'121 CLOSING_NOTICE 1 1 {count}/3 {SPECIAL_WIRE} 120000'
            assert alice.get() == f'130 ITEM_SOLD 1 1 {SPECIAL_WIRE} 120000 BID'
            assert alice.get() == '110 ITEM_STARTED 1 3 Mouse USB 10000 50000'
            assert bob.run('BUY_NOW 1') == '409 INVALID_STATE "Active item changed"'
            bob.send('BUY_NOW 3')
            assert bob.get() == '200 OK BUY_NOW 3 50000'
            assert bob.get() == '130 ITEM_SOLD 1 3 bob 50000 BUY_NOW'
            assert bob.get() == '131 QUEUE_EMPTY 1'
            assert alice.get() == '130 ITEM_SOLD 1 3 bob 50000 BUY_NOW'
            assert alice.get() == '131 QUEUE_EMPTY 1'
            assert bob.run('BID 3 15000') == '409 INVALID_STATE "No active item"'
            assert bob.run('BUY_NOW 3') == '409 INVALID_STATE "No active item"'
            assert bob.run('LIST_ITEMS') == '200 OK LIST_ITEMS 3 ACTIVE=0'
            assert bob.get() == '202 ITEM_DATA LIST_ITEMS 1 SOLD ' + item_fields + f' 120000 {SPECIAL_WIRE} {SPECIAL_WIRE} 120000'
            assert bob.get().endswith('50000 90000 50000 - - 0')
            assert bob.get() == '202 ITEM_DATA LIST_ITEMS 3 SOLD Mouse USB 10000 50000 10000 - bob 50000'
            assert alice.run('LEAVE_ROOM') == '200 OK LEAVE_ROOM'
            assert alice.run('CREATE_ROOM "New room"') == '200 OK CREATE_ROOM 3 "New room"'
            assert alice.run('ADD_ITEM ResetTest Monitor 100000 250000') == '200 OK ADD_ITEM 4'
            assert alice.expect('110 ITEM_STARTED 3 4 ')
            assert bob.run('LEAVE_ROOM') == '200 OK LEAVE_ROOM'
            assert bob.run('JOIN_ROOM 3') == '200 OK JOIN_ROOM 3 "New room"'
            assert carol.run('LEAVE_ROOM') == '200 OK LEAVE_ROOM'
            assert carol.run('JOIN_ROOM 3') == '200 OK JOIN_ROOM 3 "New room"'
            # The buy-now price is a strict upper bound for bids.
            assert bob.run('BID 4 110000') == '200 OK BID 4 110000'
            assert alice.expect('121 CLOSING_NOTICE 3 4 1/3', timeout=3)
            assert carol.run('BID 4 120000') == '200 OK BID 4 120000'
            # The new bid cancels the old pending 2/3 and restarts from 1/3.
            assert alice.expect('121 CLOSING_NOTICE 3 4 1/3', timeout=3)
            assert alice.expect('121 CLOSING_NOTICE 3 4 2/3', timeout=3)
            assert alice.expect('121 CLOSING_NOTICE 3 4 3/3', timeout=3)
            assert alice.expect(f'130 ITEM_SOLD 3 4 {SPECIAL_WIRE} 120000 BID', timeout=2)
            assert alice.run('ADD_ITEM RaceBuy Phone 50000 100000') == '200 OK ADD_ITEM 5'
            assert alice.expect('110 ITEM_STARTED 3 5 ')
            assert alice.run('ADD_ITEM Laptop New 50000 5000000') == '200 OK ADD_ITEM 6'
            # Both buyers selected item 5 before the server advanced to item 6.
            ready = threading.Barrier(2, timeout=3)
            outcomes = []
            def buy(peer):
                ready.wait()
                outcomes.append(peer.run('BUY_NOW 5'))
            x = threading.Thread(target=buy, args=(bob,))
            y = threading.Thread(target=buy, args=(carol,))
            x.start(); y.start(); x.join(timeout=4); y.join(timeout=4)
            assert sorted(outcomes) == ['200 OK BUY_NOW 5 100000', '409 INVALID_STATE "Active item changed"'], outcomes
            assert alice.expect('130 ITEM_SOLD 3 5 ', timeout=2)
            assert alice.expect('110 ITEM_STARTED 3 6 ')
            assert bob.run('BID 5 60000') == '409 INVALID_STATE "Active item changed"'
            assert bob.run('LIST_ITEMS') == '200 OK LIST_ITEMS 3 ACTIVE=6'
            assert bob.expect('202 ITEM_DATA LIST_ITEMS 6 ACTIVE Laptop New 50000 5000000 50000 - - 0')
            assert alice.run('LOGOUT') == '200 OK LOGOUT'
            assert bob.expect('111 MEMBER_EVENT 3 LEAVE alice')
            assert alice.run('LIST_ROOMS') == '401 AUTH_ERROR "Log in first"'
            assert alice.run('LOGIN alice WrongPass',('4', '5')) == '401 AUTH_ERROR "Invalid username or password"'
            assert alice.run('LOGIN alice TestPass123') == '200 OK LOGIN alice'
            assert bob.run('LIST_ROOMS').startswith('200 OK LIST_ROOMS 3')
            # Stream coalescing of multiple commands; consume each list's rows.
            bob.send_raw(b'LIST_ROOMS\r\nLIST_ROOMS\r\n')
            for _ in range(2):
                assert bob.expect('200 OK LIST_ROOMS ') == '200 OK LIST_ROOMS 3'
                for _ in range(3):
                    assert bob.expect('201 ROOM_DATA LIST_ROOMS ')
            # Long lines are accumulated across reads and validated by command syntax.
            intruder = Peer(port)
            intruder.send_raw(b'X'*10000+b'\r\nHELP\r\n')
            assert intruder.get() == '400 INVALID_REQUEST "Invalid command or argument count"'
            assert intruder.expect('200 OK HELP ')
            # Field validation is independent of total line length.
            assert intruder.run('REGISTER ' + 'x'*5000 + ' TestPass123') == '422 INVALID_DATA "Invalid account format"'
            assert intruder.run('HELP').startswith('200 OK HELP ')
            # Field validation rejects nonprintable ASCII without disconnecting.
            for byte in (0, 1, 9, 27, 31, 127, 128, 255):
                invalid = bytes([byte])
                intruder.send_raw(b'REGISTER a' + invalid + b'b pass\r\n')
                assert intruder.get() == '422 INVALID_DATA "Invalid account format"'
                intruder.send_raw(b'REGISTER unused p' + invalid + b'\r\n')
                assert intruder.get() == '422 INVALID_DATA "Invalid account format"'
                intruder.send_raw(b'LOGIN alice TestPass123' + invalid + b'\r\n')
                assert intruder.get() == '401 AUTH_ERROR "Invalid username or password"'
            intruder.send_raw(b'HELP\x00\r\nHELP\r\n')
            assert intruder.get() == '400 INVALID_REQUEST "Invalid command or argument count"'
            assert intruder.get().startswith('200 OK HELP ')
            # A CR not followed immediately by LF is rejected; the socket is then closed.
            intruder.send_raw(b'HELP\rA\nHELP\r\n')
            assert intruder.get() == '400 INVALID_REQUEST "Invalid message"'
            assert intruder.socket.recv(1) == b''
            intruder.close()
            # Pending replies are discarded when a peer half-closes without EXIT.
            half_closed = Peer(port)
            try:
                half_closed.send_raw(b'HELP\r\n' * 3)
                half_closed.socket.shutdown(socket.SHUT_WR)
                assert half_closed.socket.recv(1) == b''
            finally:
                half_closed.close()
            # 1 online account cannot log in again concurrently
            intruder = Peer(port)
            assert intruder.run('LOGIN bob TestPass123',('4', '5')) == '401 AUTH_ERROR "Account already logged in elsewhere"'
            # Disconnect releases the session; an EOF without EXIT drops that connection.
            bob.close()
            assert carol.expect('111 MEMBER_EVENT 3 LEAVE bob')
            intruder.send_raw(b'LOGIN bob TestPass123\r\n')
            assert intruder.get() == '200 OK LOGIN bob'
            intruder.socket.shutdown(socket.SHUT_WR)
            assert intruder.socket.recv(1) == b''
            intruder.close()
            # EOF cleanup releases the account; a new session can log in and exit normally.
            intruder = Peer(port)
            assert intruder.run('LOGIN bob TestPass123') == '200 OK LOGIN bob'
            assert intruder.run('EXIT') == '200 OK EXIT'
            assert intruder.socket.recv(1) == b''
            intruder.close()
            print('PASS: register/login, room permissions, FIFO, withdrawal, bids, 3 notices, buy now, TCP framing, bounds')
        finally:
            for peer in peers: peer.close()
            server.terminate()
            try: out=server.communicate(timeout=2)[0]
            except subprocess.TimeoutExpired:
                server.kill(); out=server.communicate()[0]
            if server.returncode not in (-15,0): print('Server output:',out)
        logfile=(Path(temp)/'activity.log').read_text()
        records = [line.split('\t', 3) for line in logfile.splitlines()]
        assert all(len(row) == 4 for row in records)
        assert any(row[1] == 'REGISTER' and row[2] == SPECIAL_USER for row in records)
        assert any(row[1] == 'BID' and row[2] == SPECIAL_USER for row in records)
        actions = [row[1] for row in records]
        assert actions.count('BID') == 4
        assert sum(action.startswith('SOLD_') for action in actions) == 4
        assert {'REGISTER', 'LOGIN', 'LOGOUT', 'DISCONNECT', 'CREATE_ROOM',
                'JOIN_ROOM', 'LEAVE_ROOM', 'ADD_ITEM', 'WITHDRAW_ITEM',
                'START_ITEM', 'NOTICE'}.issubset(actions)
        assert 'TestPass123' not in logfile and 'Test|Pass123' not in logfile
        server=start(port,temp)
        try:
            user=Peer(port)
            assert user.run(f'LOGIN {SPECIAL_WIRE} TestPass123') == f'200 OK LOGIN {SPECIAL_WIRE}'
            assert user.run('LOGOUT') == '200 OK LOGOUT'
            for name in EXTRA_USERS:
                encoded = wire_field(name)
                assert user.run(f'LOGIN {encoded} {extra_password(name)}') == f'200 OK LOGIN {encoded}'
                assert user.run('LOGOUT') == '200 OK LOGOUT'
            assert user.run('LOGIN bob WrongPass',('4', '5')) == '401 AUTH_ERROR "Invalid username or password"'
            assert user.run('LOGIN bob TestPass123') == '200 OK LOGIN bob'
            assert user.run('LIST_ROOMS') == '200 OK LIST_ROOMS 3' # rooms survive restart
            assert user.run('JOIN_ROOM 3') == '200 OK JOIN_ROOM 3 "New room"'
            assert user.run('LIST_ITEMS') == '200 OK LIST_ITEMS 3 ACTIVE=6'
            assert user.expect(f'202 ITEM_DATA LIST_ITEMS 4 SOLD ResetTest Monitor 100000 250000 120000 {SPECIAL_WIRE} {SPECIAL_WIRE} 120000')
            assert user.expect('202 ITEM_DATA LIST_ITEMS 6 ACTIVE Laptop New 50000 5000000 50000 - - 0')
            assert user.run('EXIT') == '200 OK EXIT'
            user.close()
        finally:
            server.terminate(); server.communicate(timeout=2)
        print('PASS: PostgreSQL accounts, rooms, items survive restart; audit file contains no passwords')

if __name__ == '__main__': main()
