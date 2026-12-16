#!/usr/bin/env python3
"""Run the real network tests in disposable PostgreSQL schemas.

Prerequisite: PostgreSQL + psql; TEST_DB_CONN_STR must point to a DATABASE
that the testing role owns. Does not touch the production auction schema.
"""
import os
import resource
import secrets
import shutil
import subprocess
import sys
import tempfile
from contextlib import contextmanager
from pathlib import Path

from integration_test import Peer, free_port, start, extra_password, test_host

ROOT = Path(__file__).resolve().parents[1]


def run(cmd, env):
    print('$', ' '.join(map(str, cmd)))
    subprocess.run(list(map(str, cmd)), check=True, env=env, cwd=ROOT)


def pg(query, conn, env):
    subprocess.run(['psql', '-X', conn, '-v', 'ON_ERROR_STOP=1', '-c', query],
                   check=True, env=env, cwd=ROOT, stdout=subprocess.DEVNULL)


@contextmanager
def room_session(env, username='alice', password='TestPass123'):
    with tempfile.TemporaryDirectory(prefix='auction-room-') as directory:
        port = free_port()
        server = start(port, directory, env)
        try:
            peer = Peer(port)
            try:
                assert peer.run(f'LOGIN {username} {password}') == f'200 OK LOGIN {username}'
                yield peer
            finally:
                peer.close()
        finally:
            server.terminate()
            server.communicate(timeout=2)


def check_room_ids(db_conn, env):
    # Seed sparse IDs to test large identifiers and ordered room lists.
    pg("INSERT INTO rooms(id,name,owner) SELECT n, 'Room ' || n, 'alice' "
       "FROM generate_series(4,2000) AS n", db_conn, env)
    pg("INSERT INTO rooms(id,name,owner) VALUES (999999,'LargeRoom','alice')", db_conn, env)
    with room_session(env) as peer:
        # The first result exceeds 64 KiB. The new room belongs only in the second list.
        peer.send_raw(b'LIST_ROOMS\r\nCREATE_ROOM Million\r\nLIST_ROOMS\r\n')
        ids = list(range(1, 2001)) + [999999]
        assert peer.get() == '200 OK LIST_ROOMS 2001'
        assert [int(peer.get().split()[3]) for _ in ids] == ids
        assert peer.get() == '200 OK CREATE_ROOM 1000000 Million'
        ids.append(1000000)
        assert peer.get() == '200 OK LIST_ROOMS 2002'
        assert [int(peer.get().split()[3]) for _ in ids] == ids
        assert peer.run('ADD_ITEM Watch New 50000 90000').startswith('200 OK ADD_ITEM ')
        assert peer.expect('110 ITEM_STARTED 1000000 ')

    # Test a large item list with a response exceeding 64 KiB.
    pg("INSERT INTO items(id,room_id,name,description,seller,start_price,buy_now_price,highest_price) "
       "SELECT n,1000000,'Bulk',repeat('x',240),'alice',50000,90000,50000 "
       "FROM generate_series(1000000,1000249) AS n", db_conn, env)
    with room_session(env) as peer:
        assert peer.run('JOIN_ROOM 1000000') == '200 OK JOIN_ROOM 1000000 Million'
        assert peer.run('LIST_ITEMS').startswith('200 OK LIST_ITEMS 251 ACTIVE=')
        rows = [peer.get() for _ in range(251)]
        assert all(row.startswith('202 ITEM_DATA LIST_ITEMS ') for row in rows)
        assert rows[0].endswith(' ACTIVE Watch New 50000 90000 50000 - - 0')
        assert rows[-1].startswith('202 ITEM_DATA LIST_ITEMS 1000249 QUEUED ')
        assert sum(len(row) + 2 for row in rows) > 64 * 1024
        assert peer.run('ADD_ITEM LargeId New 50000 90000') == '200 OK ADD_ITEM 1000250'
        assert peer.run('WITHDRAW_ITEM 1000250') == '200 OK WITHDRAW_ITEM 1000250'
        assert peer.run('LEAVE_ROOM') == '200 OK LEAVE_ROOM'
        assert peer.run('CREATE_ROOM NextRoom') == '200 OK CREATE_ROOM 1000001 NextRoom'
        assert peer.run('ADD_ITEM LargeActive New 50000 90000') == '200 OK ADD_ITEM 1000251'
        assert peer.expect('110 ITEM_STARTED 1000001 1000251 ')

    with room_session(env) as peer:
        assert peer.run('JOIN_ROOM 1000001') == '200 OK JOIN_ROOM 1000001 NextRoom'
        assert peer.run('LIST_ITEMS') == '200 OK LIST_ITEMS 1 ACTIVE=1000251'
        assert peer.expect('202 ITEM_DATA LIST_ITEMS 1000251 ACTIVE ')
        assert peer.run('LEAVE_ROOM') == '200 OK LEAVE_ROOM'
        assert peer.run('CREATE_ROOM AfterRestart') == '200 OK CREATE_ROOM 1000002 AfterRestart'
    print('PASS: large room/item lists, large IDs and restart persistence')


def check_text_lengths(env):
    # Check both text boundaries and all long username foreign keys.
    long_user = 'x' * 1000
    room_name = 'r' * 1000
    item_name = 'n' * 1000
    description = 'd' * 1000
    with room_session(env, long_user, extra_password(long_user)) as owner:
        buyer = Peer(owner.socket.getpeername()[1], test_host(1))
        try:
            assert buyer.run('LOGIN a p') == '200 OK LOGIN a'
            result = owner.run(f'CREATE_ROOM {room_name}')
            room_id = int(result.split()[3])
            assert result == f'200 OK CREATE_ROOM {room_id} {room_name}'
            assert owner.run(f'ADD_ITEM {item_name} {description} 10000 50000').startswith('200 OK ADD_ITEM ')
            assert owner.expect(f'110 ITEM_STARTED {room_id} ')
            assert buyer.run(f'JOIN_ROOM {room_id}') == f'200 OK JOIN_ROOM {room_id} {room_name}'
            result = buyer.run('LIST_ITEMS')
            item_id = int(result.split('ACTIVE=')[1])
            assert buyer.get() == f'202 ITEM_DATA LIST_ITEMS {item_id} ACTIVE {item_name} {description} 10000 50000 10000 - - 0'
            assert buyer.run(f'BUY_NOW {item_id}') == f'200 OK BUY_NOW {item_id} 50000'
            assert buyer.run('LEAVE_ROOM') == '200 OK LEAVE_ROOM'
            assert owner.run('LEAVE_ROOM') == '200 OK LEAVE_ROOM'

            result = buyer.run('CREATE_ROOM R')
            short_room = int(result.split()[3])
            assert result == f'200 OK CREATE_ROOM {short_room} R'
            result = buyer.run('ADD_ITEM N D 10000 50000')
            short_item = int(result.split()[3])
            assert owner.run(f'JOIN_ROOM {short_room}') == f'200 OK JOIN_ROOM {short_room} R'
            assert owner.run(f'BID {short_item} 20000') == f'200 OK BID {short_item} 20000'
            assert owner.run(f'BUY_NOW {short_item}') == f'200 OK BUY_NOW {short_item} 50000'
        finally:
            buyer.close()

    # Reload all rows and verify that long names and identities survive restart.
    with room_session(env, long_user, extra_password(long_user)) as peer:
        assert peer.run(f'JOIN_ROOM {room_id}') == f'200 OK JOIN_ROOM {room_id} {room_name}'
        assert peer.run('LIST_ITEMS') == '200 OK LIST_ITEMS 1 ACTIVE=0'
        assert peer.get() == f'202 ITEM_DATA LIST_ITEMS {item_id} SOLD {item_name} {description} 10000 50000 10000 - a 50000'
        assert peer.run('LEAVE_ROOM') == '200 OK LEAVE_ROOM'
        assert peer.run(f'JOIN_ROOM {short_room}') == f'200 OK JOIN_ROOM {short_room} R'
        assert peer.run('LIST_ITEMS') == '200 OK LIST_ITEMS 1 ACTIVE=0'
        assert peer.get() == f'202 ITEM_DATA LIST_ITEMS {short_item} SOLD N D 10000 50000 20000 {long_user} {long_user} 50000'
    print('PASS: 1-1000 character text fields, long username foreign keys and restart persistence')


def check_ascii_constraints(db_conn, env):
    # Direct database writes must follow the same printable ASCII rules.
    invalid_updates = [
        "UPDATE users SET username=chr(127) WHERE username='alice'",
        "UPDATE rooms SET name='Room' || chr(9) WHERE id=1",
        "UPDATE rooms SET name='' WHERE id=1",
        "UPDATE items SET name='Item' || chr(127) WHERE id=1",
        "UPDATE items SET description='Text' || chr(233) WHERE id=1",
    ]
    for statement in invalid_updates:
        pg("DO $$ BEGIN " + statement + "; "
           "RAISE EXCEPTION 'invalid ASCII accepted'; "
           "EXCEPTION WHEN check_violation THEN NULL; END $$", db_conn, env)
    print('PASS: PostgreSQL rejects invalid ASCII text fields')


def check_client_validation(env):
    # The terminal client forwards invalid field values to the server.
    with room_session(env) as peer:
        port = peer.socket.getpeername()[1]
        client = Path(os.environ.get('AUCTION_CLIENT_BIN', str(ROOT / 'build' / 'auction_client')))
        result = subprocess.run(
            [str(client), test_host(1), str(port)],
            input=b'1\na\x7fb\npass\n1\nuser\np\x00\n1\nCaf\xc3\xa9\npass\n'
                  b'1\nuser name\npass\n2\nmissing\npass\n13\n0\n',
            stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            env=env, timeout=10, check=True)
        assert result.stdout.count(b'[SERVER] 422 INVALID_DATA "Invalid account format"') == 4, result.stdout
        assert b'[SERVER] 401 AUTH_ERROR "Invalid username or password"' in result.stdout
        assert b'[SERVER] 200 OK HELP ' in result.stdout
        assert b'[SERVER] 200 OK EXIT' in result.stdout
        assert b'Invalid input.' not in result.stdout

        eof_result = subprocess.run(
            [str(client), test_host(1), str(port)],
            input=b'', stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            env=env, timeout=10, check=True)
        assert b'[SERVER] 200 OK EXIT' in eof_result.stdout, eof_result.stdout
    print('PASS: terminal client validation and Ctrl+D-to-EXIT behavior')


def check_many_connections(env):
    # Both the test and server need enough descriptors for >1024 live sockets.
    soft, hard = resource.getrlimit(resource.RLIMIT_NOFILE)
    required = 1200
    if soft < required:
        if hard != resource.RLIM_INFINITY and hard < required:
            raise RuntimeError("Raise RLIMIT_NOFILE to at least 1200 for this test")
        resource.setrlimit(resource.RLIMIT_NOFILE, (required, hard))
    with tempfile.TemporaryDirectory(prefix='auction-many-') as directory:
        port = free_port()
        server = start(port, directory, env)
        peers = []
        try:
            for i in range(1100):
                peers.append(Peer(port, test_host(i)))
            for peer in (peers[-1], peers[0], peers[1024]):
                assert peer.run('HELP').startswith('200 OK HELP ')
            for peer in peers:
                assert peer.run('HELP').startswith('200 OK HELP ')
            print('PASS: 1100 simultaneous TCP connections all respond to HELP')
        finally:
            for peer in peers:
                peer.close()
            server.terminate()
            server.communicate(timeout=5)


def suite(db_conn, many_connections=False):
    schema = 'auction_test_' + secrets.token_hex(6)
    env = os.environ.copy()
    env.pop('PGOPTIONS', None)
    pg(f'CREATE SCHEMA {schema}', db_conn, env)
    try:
        env['PGOPTIONS'] = f'-csearch_path={schema}'
        env['DB_CONN_STR'] = db_conn
        run(['psql', '-X', db_conn, '-v', 'ON_ERROR_STOP=1', '-f', 'database/schema.sql'], env)
        run([sys.executable, 'tests/integration_test.py'], env)
        # Verify database persistence independently of the server's responses.
        for sql, result in [
            ("SELECT count(*) FROM users", '8'),
            ("SELECT count(*) FROM rooms", '3'),
            ("SELECT count(*) FROM bids", '4'),
            ("SELECT count(*) FROM items WHERE status='SOLD'", '4'),
            ("SELECT count(*) FROM items WHERE id=6 AND status='ACTIVE' AND buyer IS NULL "
             "AND highest_bidder IS NULL AND highest_price=start_price", '1'),
            ("SELECT count(*) FROM users WHERE password_hash_hex='TestPass123'", '0'),
        ]:
            out = subprocess.check_output(['psql', '-X', db_conn, '-At', '-c', sql],
                                          env=env, cwd=ROOT, text=True).strip()
            assert out == result, f'Unexpected query result: {sql} => {out} (expected {result})'
        print('PASS: PostgreSQL tables contain correct users, rooms, bids and sales')
        check_room_ids(db_conn, env)
        check_text_lengths(env)
        check_ascii_constraints(db_conn, env)
        check_client_validation(env)
        if many_connections:
            check_many_connections(env)
    finally:
        env.pop('PGOPTIONS', None)
        pg(f'DROP SCHEMA {schema} CASCADE', db_conn, env)


def main():
    conn = os.environ.get('TEST_DB_CONN_STR')
    if not conn:
        raise SystemExit('Set TEST_DB_CONN_STR to a dedicated test database connection string')
    if not shutil.which('psql'):
        raise SystemExit('psql was not found (install postgresql-client)')
    if sys.argv[1:] not in ([], ['--many-connections']):
        raise SystemExit('Usage: run_postgres_tests.py [--many-connections]')
    print('IP mode:', os.environ.get('AUCTION_TEST_IP_MODE', 'mixed46'), flush=True)
    suite(conn, '--many-connections' in sys.argv)
    print('POSTGRESQL TEST SUITE COMPLETE')


if __name__ == '__main__':
    main()
