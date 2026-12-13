-- For databases created with the original six-digit room ID constraint.
-- Run once with: psql -X "$DB_CONN_STR" -v ON_ERROR_STOP=1 -f database/migrate_room_ids.sql
BEGIN;
ALTER TABLE rooms
    DROP CONSTRAINT rooms_id_check,
    ADD CONSTRAINT rooms_id_check CHECK (id > 0);
COMMIT;
