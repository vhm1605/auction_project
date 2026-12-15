-- Remove old six-digit room/item ID constraints without changing INTEGER types.
-- Stop the server, back up the database, then run:
-- psql -X "$DB_CONN_STR" -v ON_ERROR_STOP=1 -f database/migrate_room_ids.sql
BEGIN;
ALTER TABLE rooms
    DROP CONSTRAINT rooms_id_check,
    ADD CONSTRAINT rooms_id_check CHECK (id > 0);
ALTER TABLE items
    DROP CONSTRAINT items_id_check,
    ADD CONSTRAINT items_id_check CHECK (id > 0);
COMMIT;
