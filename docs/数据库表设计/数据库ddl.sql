-- QuickClip v1: fresh database only.
PRAGMA foreign_keys=ON;
BEGIN;
CREATE TABLE clip(id INTEGER PRIMARY KEY,kind TEXT NOT NULL CHECK(kind IN ('text','image','file')),digest BLOB NOT NULL CHECK(length(digest)=32),bytes INTEGER NOT NULL CHECK(bytes>=0),last_ms INTEGER NOT NULL,pinned INTEGER NOT NULL DEFAULT 0 CHECK(pinned IN(0,1)),body TEXT,CHECK((kind='text')=(body IS NOT NULL)));
CREATE INDEX clip_recent ON clip(pinned DESC,last_ms DESC,id DESC);
CREATE INDEX clip_lookup ON clip(kind,digest);
CREATE TABLE asset(clip_id INTEGER NOT NULL REFERENCES clip(id) ON DELETE CASCADE,ordinal INTEGER NOT NULL CHECK(ordinal>=0),relpath TEXT NOT NULL UNIQUE,display_name TEXT NOT NULL,format TEXT NOT NULL,bytes INTEGER NOT NULL CHECK(bytes>=0),PRIMARY KEY(clip_id,ordinal));
PRAGMA user_version=1;
COMMIT;
