#!/usr/bin/env python3
"""Run the real network tests in disposable PostgreSQL schemas.

Prerequisite: PostgreSQL + psql; TEST_DB_CONN_STR must point to a DATABASE
that the testing role owns. Does not touch the production auction schema.
"""
import os
import secrets
import shutil
import subprocess
import sys
import tempfile
from contextlib import contextmanager
from pathlib import Path

from integration_test import Peer, free_port, start

ROOT = Path(__file__).resolve().parents[1]


def run(cmd, env):
    print('$', ' '.join(map(str, cmd)))
    subprocess.run(list(map(str, cmd)), check=True, env=env, cwd=ROOT)


def pg(query, conn, env):
    subprocess.run(['psql', '-X', conn, '-v', 'ON_ERROR_STOP=1', '-c', query],
                   check=True, env=env, cwd=ROOT, stdout=subprocess.DEVNULL)


@contextmanager
def room_session(env):
    with tempfile.TemporaryDirectory(prefix='auction-room-') as directory:
        port = free_port()
        server = start(port, directory, env)
        try:
            peer = Peer(port)
            try:
                assert peer.run('LOGIN alice TestPass123') == '200 OK LOGIN alice'
                yield peer
            finally:
                peer.close()
        finally:
            server.terminate()
            server.communicate(timeout=2)


def check_room_ids(db_conn, env):
    # Seed sparse IDs in the disposable schema to exercise both boundaries.
    pg("INSERT INTO rooms(id,name,owner) SELECT n, 'Room ' || n, 'alice' "
       "FROM generate_series(4,2000) AS n", db_conn, env)
    pg("INSERT INTO rooms(id,name,owner) VALUES (999999,'OldLast','alice')", db_conn, env)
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

    pg("INSERT INTO rooms(id,name,owner) VALUES (2147483646,'Penultimate','alice')", db_conn, env)
    with room_session(env) as peer:
        assert peer.run('JOIN_ROOM 1000000') == '200 OK JOIN_ROOM 1000000 Million'
        assert peer.run('LIST_ITEMS').startswith('200 OK LIST_ITEMS 1 ACTIVE=')
        assert peer.expect('202 ITEM_DATA LIST_ITEMS ').endswith(' ACTIVE Watch New 50000 90000 50000 NONE NONE')
        assert peer.run('LEAVE_ROOM') == '200 OK LEAVE_ROOM'
        assert peer.run('CREATE_ROOM Last') == '200 OK CREATE_ROOM 2147483647 Last'
        assert peer.run('LEAVE_ROOM') == '200 OK LEAVE_ROOM'
        assert peer.run('CREATE_ROOM Overflow') == '429 LIMIT_REACHED "Room ID limit reached"'

    with room_session(env) as peer:
        assert peer.run('CREATE_ROOM Overflow') == '429 LIMIT_REACHED "Room ID limit reached"'
        assert peer.run('JOIN_ROOM 2147483648') == '422 INVALID_DATA "Invalid room ID"'
        assert peer.run('JOIN_ROOM 2147483647') == '200 OK JOIN_ROOM 2147483647 Last'
    print('PASS: large room lists, IDs above 999999, item reload and INTEGER overflow protection')


def suite(db_conn):
    schema = 'auction_test_' + secrets.token_hex(6)
    env = os.environ.copy()
    env.pop('PGOPTIONS', None)
    pg(f'CREATE SCHEMA {schema}', db_conn, env)
    try:
        env['PGOPTIONS'] = f'-csearch_path={schema}'
        env['DB_CONN_STR'] = db_conn
        run(['psql', '-X', db_conn, '-v', 'ON_ERROR_STOP=1', '-f', 'database/schema.sql'], env)
        run([sys.executable, 'tests/integration_test.py'], env)
        # Verify database persistence and logging independently of the server's responses.
        for sql, result in [
            ("SELECT count(*) FROM users", '4'),
            ("SELECT count(*) FROM rooms", '3'),
            ("SELECT count(*) FROM bids", '4'),
            ("SELECT count(*) FROM items WHERE status='SOLD'", '4'),
            ("SELECT count(*) FROM items WHERE id=6 AND status='ACTIVE' AND buyer IS NULL "
             "AND highest_bidder IS NULL AND highest_price=start_price", '1'),
            ("SELECT count(*) FROM activity_logs WHERE action LIKE 'SOLD_%'", '4'),
            ("SELECT count(*) FROM users WHERE password_hash_hex='TestPass123'", '0'),
        ]:
            out = subprocess.check_output(['psql', '-X', db_conn, '-At', '-c', sql],
                                          env=env, cwd=ROOT, text=True).strip()
            assert out == result, f'Unexpected query result: {sql} => {out} (expected {result})'
        print('PASS: PostgreSQL tables contain correct users, rooms, bids, sales and logs')
        check_room_ids(db_conn, env)
    finally:
        env.pop('PGOPTIONS', None)
        pg(f'DROP SCHEMA {schema} CASCADE', db_conn, env)


def main():
    conn = os.environ.get('TEST_DB_CONN_STR')
    if not conn:
        raise SystemExit('Set TEST_DB_CONN_STR to a dedicated test database connection string')
    if not shutil.which('psql'):
        raise SystemExit('psql was not found (install postgresql-client)')
    suite(conn)
    print('POSTGRESQL TEST SUITE COMPLETE')


if __name__ == '__main__':
    main()
